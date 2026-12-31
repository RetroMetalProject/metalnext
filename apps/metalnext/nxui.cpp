// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext's own screens (nxui.h): the outer screen with nothing running (its sections), the
// inner menu's panel over the paused game, a long load's notice. they are emu_platform's
// (emu_outer.cpp: every machine's screens, made from these), with MetalNext's own ways as CEmuOuter's hooks: the kinds
// of its files, NEXTZXOS' card image maker (once IMAGES), its first-run rules and booting the last image,
// its logo on ABOUT, METALNEXT/ignore.txt beside the card's, its folders remembered in METALNEXT/nxui.txt.
//
// The frames: HDMI 1280 x 720 and 1920 x 1080; composite's logical 720 x 240 (NTSC) or 288 (PAL), twice that
// interlaced, inside a safe area of 16 lines top and bottom on NTSC and 20 on PAL (today's
// PAL margin was too wide), 64 samples at the sides.
#include "nxui.h"
#include "nxget.h"
#include "version.h"

#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "emu_outer.h"
#include "rmkeys.h"
#include "rmlook.h"					// the look, every app's: moved from here
#include "nxlogo.h"					// made at build time from art/metalnext-logo.png (art/logo.mk)

static int C (const TRMLook &L, int nComposite, int nHDMI)	{ return RMLookC (L, nComposite, nHDMI); }

// ---- CONTROLS (a page each in
// bigger letters: the row above EXIT TO MENU: the F12 menu only). The keys as the README's Controls, shortened to fit
// composite's 37 columns: change both together
static const emu_control_t CtlKeyboard[] = {
	{"A-Z 0-9 Space", "themselves"}, {"Shift", "CAPS SHIFT"}, {"Ctrl, Alt", "SYMBOL SHIFT"},
	{"Backspace", "DELETE"}, {"Arrows", "cursor keys"}, {"Caps Lock", "CAPS LOCK"}, {"Esc, Pause", "BREAK"},
	{"Tab", "TRUE VIDEO"}, {"Left of 1", "EDIT"}, {"Two right of P", "INV VIDEO, GRAPH"},
	{"Left of Enter", "EXTEND"}, {", . ; ' - = /", "themselves"}, {"Keypad", "digits, ENTER"}, {0, 0}};
static const emu_control_t CtlFKeys[] = {
	{"F1, F4", "hard, soft reset"}, {"F3", "50 or 60 Hz"}, {"F6", "video crop (HDMI)"}, {"F7", "video scaling (HDMI)"},
	{"F8", "the CPU's speed"}, {"F9", "the NMI button"}, {"F10", "the DRIVE button"}, {"F11", "the OSD"},
	{"F12", "this menu"}, {0, 0}};	// F12 held 2 s (the launcher)
												// left out: a release card is standalone
static const emu_control_t CtlPads[] = {
	{"D-pad, left stick", "the directions"}, {"South", "B, fire 1"}, {"East", "C, fire 2"}, {"West", "A"},
	{"Start", "Start"}, {"LB, North, RB", "X, Y, Z"}, {"Select", "Mode"}, {"Home", "this menu"}, {0, 0}};
static const emu_control_t CtlBoot[] = {
	{"C, H, A", "composite, HDMI, auto"}, {"F12, Esc, Home", "the program list"}, {0, 0}};
static const emu_controls_page_t CtlPages[] = {
	{"KEYBOARD", CtlKeyboard}, {"F KEYS", CtlFKeys}, {"PADS", CtlPads}, {"AT BOOT (TAP)", CtlBoot}};
#define CTL_PAGES	((int) (sizeof CtlPages / sizeof CtlPages[0]))

// ---- MetalNext's description: the name, the Spectrum 128's stripes (slanted only here), GAMES and
// NEXTZXOS (PROGRAMS and once IMAGES; their folders are MetalNext's Open's), ABOUT drawn by MetalNext (its
// logo), CONTROLS
static const char *const s_ProgramExts[] = {".nex", ".nxs", 0};
static const char *const s_ImageExts[] = {".img", 0};
static const emu_outer_t metalnext_outer = {
	"METALNEXT",
	{RMLOOK_DECO_SLANTED, 4, {RMLOOK_RGB (0xD7, 0x00, 0x00), RMLOOK_RGB (0xD7, 0xD7, 0x00), RMLOOK_RGB (0x00, 0xD7, 0x00),
				  RMLOOK_RGB (0x00, 0xD7, 0xD7)}},
	2,
	{{"GAMES", s_ProgramExts, "", "No programs here."}, {"NEXTZXOS", s_ImageExts, "", "No card images here."}},
	{0},
	CTL_PAGES,
	CtlPages,
	"MetalNext",			// the file server's page
	METALNEXT_VERSION};

enum { SecPrograms, SecImages };	// emu_outer's order: the lists, then FILES, INPUT, NETWORK, SETTINGS, ABOUT

// ---- the logo on ABOUT (not in the header): art/metalnext-logo.png, scaled at build time
// to each output's size (art/logo.mk)
static const Tnxlogo *FindLogo (int w, int h)
{
	for (const Tnxlogo &G : nxlogo)
	{
		if (G.nWidth == w && G.nHeight == h) return &G;
	}
	return 0;
}

// This output's: 480 x 96 at 720p, 720 x 144 at 1080p; composite's pixels are narrow (720 x 240 or 288 shown 4:3), so
// the 5:1 logo is 11.25 or 9.375 times as wide as it is high there, its rows twice as many when interlaced
static const Tnxlogo *Logo (const TRMLook &L, const TEmuUIFrame &F)
{
	if (!L.bComposite)
	{
		return L.S.nWidth >= 1920 ? FindLogo (720, 144) : FindLogo (480, 96);
	}
	const int k = F.Full.nHeight >= 480 ? 2 : 1;
	return FindLogo (F.b50 ? 300 : 360, 32 * k);
}

// Its premultiplied pixels over what is drawn there
static void DrawLogo (const TRMSurface &S, int x, int y, const Tnxlogo &G)
{
	for (int r = 0; r < G.nHeight; r++)
	{
		if (y + r < 0 || y + r >= S.nHeight) continue;
		uint32_t *d = S.pPixels + (size_t) (y + r) * S.nPitch;
		const uint32_t *s = G.pPixels + (size_t) r * G.nWidth;
		for (int c = 0; c < G.nWidth; c++)
		{
			const uint32_t p = s[c], a = p >> 24;
			if (a == 0 || x + c < 0 || x + c >= S.nWidth) continue;
			const uint32_t q = d[x + c], k = 255 - a;
			const uint32_t r8 = ((p >> 16) & 0xFF) + (((q >> 16) & 0xFF) * k + 127) / 255;
			const uint32_t g8 = ((p >> 8) & 0xFF) + (((q >> 8) & 0xFF) * k + 127) / 255;
			const uint32_t b8 = (p & 0xFF) + ((q & 0xFF) * k + 127) / 255;
			d[x + c] = 0xFF000000U | std::min (r8, 255U) << 16 | std::min (g8, 255U) << 8 | std::min (b8, 255U);
		}
	}
}

// ---- the card image maker (the Pi's: nxmake.cpp, registered as it starts: a plain static, set before any
// constructor could clear it): from a folder of System/Next's files to METALNEXT/nextzxos.img
static TNxMaker s_Maker;

void NxUISetMaker (const TNxMaker &rMaker)
{
	s_Maker = rMaker;
}

// ---- NextZXOS downloaded from SpecNext (nxget.h; the Pi's nxget.cpp registers it as it starts, a plain static too):
// offered while the card has neither the card image nor a folder of System/Next's files in METALNEXT
static TNxGetter s_Getter;

void NxUISetGetter (const TNxGetter &rGetter)
{
	s_Getter = rGetter;
}

#define IMAGE_PATH	"METALNEXT/nextzxos.img"
#define GAMES_DIR	"METALNEXT/GAMES"		// the release's games

class CNxOuter : public CEmuOuter
{
public:
	CNxOuter (void)
	:	CEmuOuter (&metalnext_outer)
	{
		m_Ignore.AddBuiltIn ("METALNEXT/system");	// MetalNext's own system folder, beside rmbrowse's built-in entries
	}

	int Open (const char *pLast, bool bStay, char *pStart, size_t nStart) override;

protected:
	const char *const *IgnoreFiles (void) override
	{
		static const char *const Files[] = {"ignore.txt", "METALNEXT/ignore.txt", 0};	// the card's (every app's), MetalNext's
		return Files;
	}
	const char *HiddenNote (void) override			{ return "SD:/ignore.txt, METALNEXT/ignore.txt"; }
	std::string RememberPath (void) override		{ return "METALNEXT/nxui.txt"; }
	std::string RememberKey (unsigned nList) override	{ return nList == 0 ? "programs" : "images"; }
	const char *RememberHeader (void) override		{ return "MetalNext's outer screen: each list's folder, the section"; }
	void RowLook (unsigned nList, const std::string &rDir, const TRMBrowseRow &rRow, std::string &rKind, uint32_t &rInk,
		      uint32_t &rKindInk) override;
	std::string Describe (unsigned nList, const std::string &rDir, const TRMBrowseRow &rRow) override;
	const char *const *ListKeys (unsigned nList) override;
	const char *const *FilesLines (void) override;
	bool DrawsAbout (void) override				{ return true; }
	void DrawAbout (const TRMLook &rLook, const TEmuUIFrame &rFrame, int nActive) override;
	void DrawOver (const TRMLook &rLook, const TEmuUIFrame &rFrame) override;
	bool KeyOver (unsigned nKey) override;
	bool ListKey (unsigned nKey, unsigned nList) override;
	bool StartCheck (const std::string &rPath) override;

private:
	bool SystemFiles (const std::string &rDir);
	bool SystemSelected (void);			// IMAGES' selection is a folder of System/Next's files
	bool CheckOffer (void);				// NextZXOS's download offered (m_bOffer), looked at again
	bool AskMakeFrom (const std::string &rFolder);	// the card image maker's question on a folder of System/Next's files

	enum TAsk { AskNone, AskMake, AskResize, AskDelete, AskDownload };
	bool SizeFits (int nStep) const;		// the size questions' sizes: the files fit, not today's
	void AskSize (int nStep, int nWay);		// the first size that fits from nStep on, nWay -1 or 1
	void DrawKeys (const TRMLook &L, int x, int y, const char *const *pKeys);

	TAsk			m_Ask = AskNone;	// the card image maker's question up, and which
	std::string		m_MakeFrom;		// AskMake: the folder of System/Next's files
	std::string		m_Image;		// AskResize: the image; AskDelete: the new one
	std::string		m_Old;			// AskDelete: the original, renamed
	unsigned		m_nMakeFiles = 0;	// the files
	unsigned long long	m_nMakeBytes = 0;	// their bytes
	unsigned long long	m_nNeeds = 0;		// AskResize: the bytes a new image needs for them
	unsigned long long	m_nImageSize = 0;	// AskResize: the image's size; AskDelete: the original's
	unsigned long long	m_nFree = 0;		// the card's free bytes as the question opened
	int			m_nStep = 2;		// the size chosen (StepSize)
	bool			m_bChecked = false;	// AskDelete: the copy compared with the original
	bool			m_bSure = false;	// AskDelete: Enter once ("ENTER again")
	std::string		m_SysChecked;		// the folder last checked for System/Next's files, and the answer
	bool			m_bSysFiles = false;
	bool			m_bOffer = false;	// NextZXOS's download offered (CheckOffer, at boot and on its key)
};

bool CNxOuter::SystemFiles (const std::string &rDir)
{
	if (s_Maker.SystemFiles == 0) return false;
	if (rDir.size () > 5 && rDir.compare (rDir.size () - 5, 5, ".part") == 0) return false;	// a download being made
	if (rDir != m_SysChecked)
	{
		m_SysChecked = rDir;
		m_bSysFiles = s_Maker.SystemFiles (rDir);
	}
	return m_bSysFiles;
}

// No card image and no folder of System/Next's files in METALNEXT, and a download to offer
bool CNxOuter::CheckOffer (void)
{
	m_bOffer = false;
	if (s_Getter.Get == 0 || Exists (IMAGE_PATH)) return false;
	const TRMBrowseCard Card = EmuOuterCard ();
	std::vector<TRMBrowseEntry> Entries;
	if (Card.List != 0 && Card.List ("METALNEXT", Entries))
	{
		for (const TRMBrowseEntry &E : Entries)
		{
			if (E.bDir && SystemFiles (RMBrowseJoin ("METALNEXT", E.Name))) return false;
		}
	}
	m_bOffer = true;
	return true;
}

bool CNxOuter::AskMakeFrom (const std::string &rFolder)
{
	m_MakeFrom = rFolder;
	m_nFree = s_Maker.Free != 0 ? s_Maker.Free () : 0;
	if (s_Maker.Count == 0 || !s_Maker.Count (m_MakeFrom, m_nMakeFiles, m_nMakeBytes))
	{
		m_Note = "Cannot read SD:/" + m_MakeFrom;
		return false;
	}
	m_Ask = AskMake;
	m_nStep = 2;					// 1 GB, as before
	if (!SizeFits (m_nStep)) AskSize (m_nStep, 1);
	return true;
}

bool CNxOuter::SystemSelected (void)
{
	const CRMBrowseList &rL = m_Lists[1];
	return !rL.Rows.empty () && rL.Rows[rL.nSel].bDir && rL.Rows[rL.nSel].Name != ".."
	       && SystemFiles (RMBrowseJoin (rL.Dir, rL.Rows[rL.nSel].Name));
}

// ---- the lists: NEX programs, their states, card images
static const char *Kind (const TRMBrowseRow &R)
{
	if (R.bDir) return R.Name == ".." ? "UP" : "FOLDER";
	const std::string E = RMBrowseExt (R.Name);
	return E == ".nex" ? "NEX" : E == ".nxs" ? "STATE" : E == ".img" ? "IMAGE" : E == ".sna" ? "SNA" : E == ".z80" ? "Z80" : "";
}

void CNxOuter::RowLook (unsigned nList, const std::string &rDir, const TRMBrowseRow &R, std::string &rKind, uint32_t &rInk,
			uint32_t &rKindInk)
{
	(void) nList, (void) rDir;
	rKind = Kind (R);
	rInk = R.bDir ? RMLookFolder : RMBrowseExt (R.Name) == ".nxs" ? RMLookState : RMLookText;
	rKindInk = 0;
}

std::string CNxOuter::Describe (unsigned nList, const std::string &rDir, const TRMBrowseRow &R)
{
	const bool bSys = nList == 1 && R.bDir && R.Name != ".." && SystemFiles (RMBrowseJoin (rDir, R.Name));
	const std::string E = RMBrowseExt (R.Name);
	std::string s = bSys ? "System/Next's files: M to make the card image" : R.bDir ? (R.Name == ".." ? "the folder above" : "folder")
			: E == ".nex" ? "NEX program" : E == ".nxs" ? "a program's state" : "card image: M to resize";
	if (R.nSaves > 0) s += R.nSaves == 1 ? ", 1 save" : ", " + std::to_string (R.nSaves) + " saves";
	return s;
}

const char *const *CNxOuter::ListKeys (unsigned nList)
{
	static const char *const KeysSystem[] = {"ENTER", "open", "M", "make card image", "ESC", "back", "CTRL < >", "section", 0};
	static const char *const KeysImage[] = {"ENTER", "start", "M", "resize image", "ESC", "back", "CTRL < >", "section", 0};
	static const char *const KeysOffer[] = {"ENTER", "open", "D", "download NextZXOS", "ESC", "back", "CTRL < >", "section", 0};
	if (nList != 1) return 0;
	if (SystemSelected ()) return KeysSystem;
	const CRMBrowseList &rL = m_Lists[1];
	if (!rL.Rows.empty () && !rL.Rows[rL.nSel].bDir && RMBrowseExt (rL.Rows[rL.nSel].Name) == ".img") return KeysImage;
	return m_bOffer ? KeysOffer : 0;
}

// ---- the sizes: 512 MB to 3.5 GB in steps of 512 MB (1-7), then 4 GB (8: NX_IMAGE_MAX)
#define STEPS	8

static unsigned long long StepSize (int nStep)	{ return nStep >= STEPS ? NX_IMAGE_MAX : (unsigned long long) nStep * NX_IMAGE_STEP; }

bool CNxOuter::SizeFits (int nStep) const
{
	if (nStep < 1 || nStep > STEPS) return false;
	const unsigned long long n = StepSize (nStep);
	if (m_Ask == AskMake) return m_nMakeBytes + m_nMakeBytes / 8 <= n / 100 * 98;	// as nxmake.cpp, a cluster's waste guessed
	return n != m_nImageSize && m_nNeeds <= n / 100 * 98;
}

void CNxOuter::AskSize (int nStep, int nWay)
{
	for (int i = nStep; i >= 1 && i <= STEPS; i += nWay)
	{
		if (SizeFits (i)) { m_nStep = i; return; }
	}
}

// M (a pad's X) in NEXTZXOS: on a folder of System/Next's files, the card image maker's question; on an image, RESIZE IMAGE
bool CNxOuter::ListKey (unsigned nKey, unsigned nList)
{
	if ((nKey != 'm' && nKey != 'o' && nKey != 'd') || nList != 1 || s_Maker.Count == 0) return false;
	const CRMBrowseList &rL = m_Lists[1];
	const bool bImage = !rL.Rows.empty () && !rL.Rows[rL.nSel].bDir && RMBrowseExt (rL.Rows[rL.nSel].Name) == ".img";
	// D (or M, a pad's X, on a row it does nothing for): NextZXOS's download, while the card has nothing to make an
	// image from
	if (!SystemSelected () && !bImage && CheckOffer ())
	{
		m_Ask = AskDownload;
		return true;
	}
	if (nKey == 'd' || rL.Rows.empty ()) return false;
	const TRMBrowseRow &R = rL.Rows[rL.nSel];
	const std::string Path = RMBrowseJoin (rL.Dir, R.Name);
	m_nFree = s_Maker.Free != 0 ? s_Maker.Free () : 0;
	if (SystemSelected ())
	{
		AskMakeFrom (Path);
		return true;
	}
	if (R.bDir || RMBrowseExt (R.Name) != ".img" || s_Maker.Image == 0) return false;
	m_Image = Path;
	if (!s_Maker.Image (m_Image, m_nImageSize, m_nMakeFiles, m_nMakeBytes, m_nNeeds))
	{
		m_Note = "Not a card image: no FAT volume in it";
		return true;
	}
	m_Ask = AskResize;
	m_nStep = 0;
	for (int i = 1; i <= STEPS && m_nStep == 0; i++)	// the first size over today's, else the largest under it
	{
		if (StepSize (i) > m_nImageSize && SizeFits (i)) m_nStep = i;
	}
	for (int i = STEPS; i >= 1 && m_nStep == 0; i--)
	{
		if (SizeFits (i)) m_nStep = i;
	}
	if (m_nStep == 0)
	{
		m_Ask = AskNone;
		m_Note = "No other size holds its files";
	}
	return true;
}

// A NEX program needs the card image: fast mode's base comes from it (164)
bool CNxOuter::StartCheck (const std::string &rPath)
{
	if (RMBrowseExt (rPath) == ".nex" && !Exists (IMAGE_PATH))
	{
		m_Note = CheckOffer () ? "NextZXOS first: NEXTZXOS, D to download it" : "Make card image first: NEXTZXOS, sn-lite, M";
		return false;
	}
	return true;
}

// ---- the card image maker's questions over NEXTZXOS: Left and Right the size, Enter makes it, anything else cancels;
// after a resize, the original: Enter twice deletes it, anything else keeps it
void CNxOuter::DrawKeys (const TRMLook &L, int x, int y, const char *const *pKeys)
{
	const TRMFont &Sm = *L.pSmall;
	for (int i = 0; pKeys[i] != 0; i += 2)
	{
		x += RMText (L.S, x, y, pKeys[i], Sm, RMLookCyan, RMLookPanel) + Sm.nWidth;
		x += RMText (L.S, x, y, pKeys[i + 1], Sm, RMLookTabText, RMLookPanel) + C (L, 16, 24);
	}
}

void CNxOuter::DrawOver (const TRMLook &L, const TEmuUIFrame &F)
{
	(void) F;
	if (m_Ask == AskNone || m_nSection != SecImages) return;
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &Sm = *L.pSmall;
	const int nRows = m_Ask == AskMake ? 6 : m_Ask == AskResize || m_Ask == AskDownload ? 5 : 4;
	const int lh = T.nHeight + C (L, 3, 10), th = L.nRow + C (L, 4, 16);
	const int w = std::min (S.nWidth - 2 * L.nPad, C (L, 560, S.nWidth * 7 / 10)), h = th + C (L, 4, 14) + nRows * lh + C (L, 4, 14) + Sm.nHeight + C (L, 6, 24);
	const int x = (S.nWidth - w) / 2, y = (S.nHeight - h) / 2 + C (L, 10, 40);
	static const char *const Titles[] = {"", "MAKE THE CARD IMAGE", "RESIZE IMAGE", "DELETE ORIGINAL IMAGE?", "DOWNLOAD NEXTZXOS"};
	RMLookBox (L, x, y, w, h, th, Titles[m_Ask], RMLookCyan);
	const int lx = x + C (L, 8, 24), vx = x + C (L, 48, 140), vw = w - (vx - x) - C (L, 8, 24);
	int ry = y + th + C (L, 4, 14);
	auto Row = [&] (const char *pLabel, const std::string &rText, uint32_t nInk)
	{
		if (pLabel != 0) RMText (S, lx, ry, pLabel, T, RMLookDim, RMLookPanel);
		RMText (S, vx, ry, rText.c_str (), T, nInk, RMLookPanel, vw);
		ry += lh;
	};
	const unsigned long long nSize = StepSize (m_nStep);
	const std::string Size = "<  " + NxSize (nSize) + "  >", Files = std::to_string (m_nMakeFiles) + " files, "
		+ std::to_string ((m_nMakeBytes + (1 << 19)) >> 20) + " MB";
	const std::string Free = "Needs " + NxSize (nSize) + " free: the card has " + NxSize (m_nFree) + ".";
	const uint32_t nFreeInk = m_nFree >= nSize + (16ull << 20) ? RMLookText : RMLookFolder;
	const int ky = y + h - Sm.nHeight - C (L, 4, 16);
	if (m_Ask == AskMake)
	{
		Row ("FROM", "SD:/" + m_MakeFrom + "/", RMLookText);
		Row (0, "System/Next's " + Files, RMLookDim);
		Row ("TO", "SD:/" IMAGE_PATH, RMLookText);
		Row ("SIZE", Size, RMLookCyan);
		bool bThere = false;
		for (const TRMBrowseRow &R : m_Lists[1].Rows)
		{
			bThere |= m_Lists[1].Dir == "METALNEXT" && strcasecmp (R.Name.c_str (), "nextzxos.img") == 0;
		}
		if (!bThere) bThere = Exists (IMAGE_PATH);
		Row (0, bThere ? "It replaces the nextzxos.img there." : "", RMLookFolder);
		RMText (S, lx, ry, ("A few minutes. " + Free).c_str (), T, nFreeInk, RMLookPanel, w - 2 * (lx - x));
		static const char *const Keys[] = {"< >", "size", "ENTER", "make it", "ESC", "cancel", 0};
		DrawKeys (L, lx, ky, Keys);
	}
	else if (m_Ask == AskDownload)
	{
		const bool bOnline = s_Getter.Online != 0 && s_Getter.Online ();
		char Size[32];
		snprintf (Size, sizeof Size, ", %llu MB", (NX_GET_SIZE + (1 << 19)) >> 20);
		Row ("FROM", "SpecNext: " NX_GET_HOST, RMLookText);
		Row ("FILE", std::string (NX_GET_ZIP) + Size, RMLookText);
		Row ("TO", "SD:/" NX_GET_FOLDER "/", RMLookText);
		Row (0, std::to_string (NX_GET_FILES) + " files, " + std::to_string ((NX_GET_UNPACKED + (1 << 19)) >> 20)
			+ " MB; then the card image.", RMLookDim);
		Row (0, bOnline ? "About 5 minutes on a cable. NextZXOS is SpecNext's." : "No network: plug in a cable, or JOIN Wi-Fi in NETWORK.",
		     bOnline ? RMLookText : RMLookFolder);
		static const char *const Keys[] = {"ENTER", "download", "ESC", "cancel", 0};
		DrawKeys (L, lx, ky, Keys);
	}
	else if (m_Ask == AskResize)
	{
		Row ("FILE", "SD:/" + m_Image, RMLookText);
		Row ("NOW", NxSize (m_nImageSize) + ": " + Files, RMLookDim);
		Row ("NEW", Size, RMLookCyan);
		Row (0, "Makes a resized copy; deleting the original is optional.", RMLookDim);
		RMText (S, lx, ry, Free.c_str (), T, nFreeInk, RMLookPanel, w - 2 * (lx - x));
		static const char *const Keys[] = {"< >", "size", "ENTER", "resize", "ESC", "cancel", 0};
		DrawKeys (L, lx, ky, Keys);
	}
	else
	{
		Row ("NEW", "SD:/" + m_Image + ", " + NxSize (nSize), RMLookText);
		Row (0, m_bChecked ? "Verification succeeded." : "Verification skipped.", m_bChecked ? RMLookState : RMLookFolder);
		Row ("OLD", "SD:/" + m_Old + ", " + NxSize (m_nImageSize), RMLookText);
		Row (0, "Deleting it frees " + NxSize (m_nImageSize) + ".", RMLookFolder);
		static const char *const Keys[] = {"ENTER", "delete it", "ESC", "keep it", 0};
		static const char *const Sure[] = {"ENTER", "again: delete it", "ESC", "keep it", 0};
		DrawKeys (L, lx, ky, m_bSure ? Sure : Keys);
	}
}

static std::string Name (const std::string &rPath)	{ return rPath.substr (rPath.rfind ('/') + 1); }

bool CNxOuter::KeyOver (unsigned nKey)
{
	if (m_Ask == AskNone) return false;
	const TAsk Ask = m_Ask;
	if ((Ask == AskMake || Ask == AskResize) && (nKey == RMKeyLeft || nKey == RMKeyRight || nKey == RMKeyPageUp || nKey == RMKeyPageDown))
	{
		const int nWay = nKey == RMKeyLeft || nKey == RMKeyPageUp ? -1 : 1;
		AskSize (m_nStep + nWay, nWay);
		return true;
	}
	if (Ask == AskDelete && nKey == RMKeyEnter && !m_bSure)
	{
		m_bSure = true;
		return true;
	}
	m_Ask = AskNone;
	m_bSure = false;
	if (nKey != RMKeyEnter)
	{
		if (Ask == AskDelete) m_Note = "Kept SD:/" + m_Old;
		return true;
	}
	std::string Why;
	if (Ask == AskDownload && s_Getter.Get != 0)
	{
		if (s_Getter.Get (Why))
		{
			m_SysChecked.clear ();
			m_Lists[1].Dir = "METALNEXT";
			Read (1, std::string (NX_GET_FOLDER).substr (strlen ("METALNEXT/")));
			m_bOffer = false;
			if (AskMakeFrom (NX_GET_FOLDER)) m_Note = "Downloaded: now the card image";	// straight on
		}
		else
		{
			Read (1);
			m_Note = Why == "cancelled" ? "Cancelled: nothing kept" : "Not downloaded: " + Why;
		}
	}
	else if (Ask == AskMake && s_Maker.Make != 0)
	{
		if (s_Maker.Make (m_MakeFrom, IMAGE_PATH, StepSize (m_nStep), Why))
		{
			m_Lists[1].Dir = "METALNEXT";
			Read (1, "nextzxos.img");
			m_Note = "Made SD:/" IMAGE_PATH;
			m_bOffer = false;
		}
		else
		{
			Read (1);
			m_Note = Why == "cancelled" ? "Cancelled: nothing made" : "Not made: " + Why;
		}
		m_SysChecked.clear ();
	}
	else if (Ask == AskResize && s_Maker.Resize != 0)
	{
		std::string Old;
		const TNxResize Result = s_Maker.Resize (m_Image, StepSize (m_nStep), Old, Why);
		Read (1, Name (m_Image));
		if (Result == NxResizeVerified || Result == NxResizeUnverified)
		{
			m_Ask = AskDelete;
			m_Old = Old;
			m_bChecked = Result == NxResizeVerified;
		}
		else m_Note = Result == NxResizeCancelled ? "Cancelled: the image is as it was" : "Not resized: " + Why;
	}
	else if (Ask == AskDelete && s_Maker.Remove != 0)
	{
		const bool bOK = s_Maker.Remove (m_Old);
		Read (1, Name (m_Image));
		m_Note = (bOK ? "Deleted SD:/" : "Cannot delete SD:/") + m_Old;
	}
	return true;
}

// ---- FILES: File Commander opens card images too
const char *const *CNxOuter::FilesLines (void)
{
	static const char *const Lines[] = {
		"Copy, move and delete the card's files.", "Card images (.img) open as folders.", 0};
	return Lines;
}

// ---- ABOUT: the logo, the version, the credits
void CNxOuter::DrawAbout (const TRMLook &L, const TEmuUIFrame &F, int nActive)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &M = *L.pSmall;
	int y = EmuOuterHeader (L, *m_pOuter, nActive) + C (L, 6, 36);
	const Tnxlogo *pLogo = Logo (L, F);
	if (pLogo != 0)
	{
		DrawLogo (S, (S.nWidth - pLogo->nWidth) / 2, y, *pLogo);
		y += pLogo->nHeight + C (L, 6, 24);
	}
	else						// a size nxlogo.h lacks: the name in letters
	{
		const int k = L.bComposite ? 2 : RMLookBig (L), tw = RMTextWidth ("METALNEXT", *L.pTitle) * k;
		RMTextScaled (S, (S.nWidth - tw) / 2, y, "METALNEXT", *L.pTitle, k, RMLookCyan, RMLookBack);
		y += L.pTitle->nHeight * k + C (L, 6, 24);
	}
	char Version[64];
	snprintf (Version, sizeof Version, "Version " METALNEXT_VERSION " (build %s)", F.pBuild != 0 ? F.pBuild : "");
	// "Part of Retro Metal Project" (MetalNext's card a RetroMetal card)
	// too long for composite's 720: its words end the copyright's line, the address alone below (no
	// line more, NTSC's 480 are full)
	static const char Source[] = "The program and its source code: https://github.com/RetroMetalProject/metalnext";
	const bool bSplit = RMTextWidth (Source, T) > S.nWidth - 2 * L.nPad;
	const char *const Lines[] = {Version, "A ZX Spectrum Next emulator for the Raspberry Pi", "Part of Retro Metal Project",
				     bSplit ? "\xA9 2026 David Programa. The program and its source code:" : "\xA9 2026 David Programa",
				     bSplit ? strchr (Source, ':') + 2 : Source, 0};
	for (int i = 0; Lines[i] != 0; i++, y += T.nHeight + C (L, 1, 6))
	{
		const uint32_t Ink = i == 4 ? RMLookCyan : i == 0 || i == 2 ? RMLookDim : RMLookText;
		if (i == 3) y += C (L, 3, 16);
		RMText (S, (S.nWidth - RMTextWidth (Lines[i], T)) / 2, y, Lines[i], T, Ink, RMLookBack);
	}
	y += C (L, 3, 16);
	const int w = S.nWidth - 2 * L.nPad - C (L, 0, 160);
	y = RMLookParagraph (L, y, w, "This program comes with ABSOLUTELY NO WARRANTY. It is free software: you may redistribute it "
			     "and change it under the GNU General Public License, version 3 (COPYING on the card).", M, RMLookText);
	y += C (L, 3, 16);
	// Mbed TLS credited since its download came in; short enough for NTSC's 480 lines
	RMLookParagraph (L, y, w, "Built on Circle (Rene Stange), circle-stdlib (Stephan M\xFChlstrasser) and Mbed TLS; z80cpp (Jos\xE9 "
			 "Luis S\xE1nchez), z80emu (Lin Ke-Fong); parts after jnext (Jorge Gonz\xE1lez); the Next's boot ROM (System/Next, "
			 "GPL-3.0). "
			 "NextZXOS and TBBLUE.FW are SpecNext's, from specnext.com.", M, RMLookDim);
	char Where[96];
	snprintf (Where, sizeof Where, "%s, %s", F.pBoard != 0 ? F.pBoard : "", F.bLaunched ? "launched" : "standalone");
	if (F.pMessage != 0) RMLookStatusLine (L, "MetalNext", F.pMessage, RMLookFolder);
	else RMLookStatusLine (L, "Put your games in the METALNEXT/ folder.", Where);	// here: NTSC's 480 lines are full
	// Enter: the technical page (emu_outer's)
	static const char *const Keys[] = {"ENTER", "info", "CTRL < >", "section", "ESC", "launcher", 0};
	static const char *const KeysAlone[] = {"ENTER", "info", "CTRL < >", "section", 0};
	RMLookFooter (L, (F.bLaunched ? Keys : KeysAlone) + (F.pInfo != 0 ? 0 : 2), F.pVideo);
}

// ---- at boot and back from a program: where the lists stand, or the last image booted at once (as a Next boots its
// card) unless a key was held
int CNxOuter::Open (const char *pLast, bool bStay, char *pStart, size_t nStart)
{
	ReadIgnore ();
	Recall ();
	m_Lists[0].bRead = m_Lists[1].bRead = false;	// read again in their folders (at boot they are unread anyway)
	std::vector<TRMBrowseEntry> Games;		// a first boot: PROGRAMS at the release's games
	const TRMBrowseCard Card = EmuOuterCard ();
	if (!m_bRecalled && Card.List != 0 && Card.List (GAMES_DIR, Games))
	{
		m_Lists[0].Dir = GAMES_DIR;
	}
	const std::string Last = RMBrowseCardPath (pLast != 0 ? pLast : "");
	if (!Last.empty () && RMBrowseExt (Last) == ".img" && Exists (Last) && !bStay)
	{
		m_nSection = SecImages;
		m_Lists[1].Dir = RMBrowseParent (Last.find ('/') != std::string::npos ? Last : std::string ());
		Read (1, Last.substr (Last.rfind ('/') + 1));
		return Start (Last, pStart, nStart);		// as a Next boots its card
	}
	if (!Exists (IMAGE_PATH))		// no card image yet: IMAGES at METALNEXT, on System/Next's files if there
	{
		if (s_Getter.Prepare != 0) s_Getter.Prepare ();	// a new card: METALNEXT made, so the list reads
		m_nSection = SecImages;
		m_Lists[1].Dir = "METALNEXT";
		Read (1);
		std::string Sys;
		for (const TRMBrowseRow &R : m_Lists[1].Rows)
		{
			if (R.bDir && R.Name != ".." && SystemFiles (RMBrowseJoin (m_Lists[1].Dir, R.Name)))
			{
				Sys = R.Name;
				break;
			}
		}
		if (!Sys.empty ()) Read (1, Sys);
		else if (CheckOffer ()) m_Note = "NextZXOS isn't on this card: D to download it from specnext.com";
		return EmuUINone;
	}
	if (!Last.empty () && Exists (Last))
	{
		const unsigned n = RMBrowseExt (Last) == ".img" ? 1 : 0;
		if (!m_bRecalled) m_nSection = n == 1 ? SecImages : SecPrograms;	// else where the user left it
		m_Lists[n].Dir = Last.find ('/') != std::string::npos ? Last.substr (0, Last.rfind ('/')) : std::string ();
		Read (n, Last.substr (Last.rfind ('/') + 1));
		return EmuUINone;
	}
	if (Last.empty () && Exists (IMAGE_PATH))	// a first boot: the card image
	{
		m_nSection = SecImages;
		m_Lists[1].Dir = "METALNEXT";
		Read (1, "nextzxos.img");
	}
	return EmuUINone;
}

// ---- emu_ui: MetalNext's controller
static CNxOuter s_Nx;

static int Open (const char *pLast, bool bStay, char *pStart, size_t nStart)	{ return s_Nx.Open (pLast, bStay, pStart, nStart); }
static void Draw (const TEmuUIFrame &F)						{ s_Nx.Draw (F); }
static int Key (unsigned nKey, const TEmuUIFrame &F, TEmuUIAct &rAct)		{ return s_Nx.Key (nKey, F, rAct); }
static void Menu (const TEmuUIFrame &F, const TEmuMenuModel &M, int *pRect)	{ s_Nx.Menu (F, M, pRect); }
static void Progress (const TEmuUIFrame &F, const emu_progress_t &P)		{ s_Nx.Progress (F, P); }
static void Run (const TEmuUIHost &rHost)					{ s_Nx.Run (rHost); }
static void Controls (const TEmuUIFrame &F, int nPage)				{ s_Nx.Controls (F, nPage); }

extern "C" const struct emu_ui metalnext_ui = {Open, Draw, Key, Menu, Progress, Run, Controls, CTL_PAGES};
