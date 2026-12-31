// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// RaspMetal: every machine's outer screen and inner menu. See emu_outer.h. The screens are MetalNext's
// (apps/metalnext/nxui.cpp), made general: the same rmlook calls, the machine's name, decoration, lists and texts.
#include "emu_outer.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

static_assert (sizeof (TEmuMenuRow) == sizeof (TRMLookMenuRow) && offsetof (TEmuMenuRow, pValue) == offsetof (TRMLookMenuRow, pValue),
	       "the platform's menu rows are rmlook's");	// passed to RMLookMenu as they are

static int C (const TRMLook &L, int nComposite, int nHDMI)	{ return RMLookC (L, nComposite, nHDMI); }

int EmuOuterSections (const emu_outer_t &O)	{ return O.nlists + 5; }

int EmuOuterSection (const emu_outer_t &O, int nSection)
{
	return nSection < O.nlists ? nSection : EmuOuterFiles + (nSection - O.nlists);
}

TRMLook EmuOuterLook (const TEmuUIFrame &F, const emu_outer_t &O)
{
	return RMLookLayout (F.Full, F.bComposite, F.b50, F.bOverscan, O.name, &O.deco);
}

int EmuOuterHeader (const TRMLook &L, const emu_outer_t &O, int nActive)
{
	const char *Names[EMU_OUTER_LISTS + 5];
	int n = 0;
	for (int i = 0; i < O.nlists; i++) Names[n++] = O.lists[i].title;
	Names[n++] = "FILES";
	Names[n++] = "INPUT";				// the keyboard, the players, the buttons
	Names[n++] = "NETWORK";				// the connection, the clock, the file server (MetalNext: Wi-Fi)
	Names[n++] = "SETTINGS";
	Names[n++] = "ABOUT";
	return RMLookHeader (L, Names, n, nActive);
}

static void DrawList (const TRMLook &L, const TEmuUIFrame &F, const emu_outer_t &O, TEmuOuterView &V)
{
	const emu_list_t &rList = O.lists[V.nSection];
	const int y = EmuOuterHeader (L, O, V.nSection) + C (L, 3, 8);
	if (V.pNotice != 0)		// the user's files missing: the notice, no list
	{
		const emu_notice_t &N = *V.pNotice;
		RMLookNoticeBody (L, y + C (L, 5, 32), N.heading, N.line, N.step, N.detail);
		RMLookStatusLine (L, "", F.pMessage != 0 ? F.pMessage : "", RMLookFolder);
		static const char *const Keys[] = {"ENTER", "look again", "ESC", "back", "CTRL < >", "section", 0};
		RMLookFooter (L, Keys, F.pVideo);
		return;
	}
	int nTop = V.pTop != 0 ? *V.pTop : 0;
	RMLookListBody (L, y, V.pWhere, V.pRows, V.nRows, V.nSel, &nTop,
			V.pEmpty != 0 ? V.pEmpty : rList.empty != 0 ? rList.empty : "Nothing here.");
	if (V.pTop != 0) *V.pTop = nTop;
	if (F.pMessage != 0) RMLookStatusLine (L, V.pSelLeft != 0 ? V.pSelLeft : "", F.pMessage, RMLookFolder);
	else RMLookStatusLine (L, V.pSelLeft != 0 ? V.pSelLeft : "", V.pSelRight != 0 ? V.pSelRight : "");
	static const char *const Keys[] = {"ENTER", "start", "ESC", "back", "CTRL < >", "section", 0};
	RMLookFooter (L, V.pListKeys != 0 ? V.pListKeys : Keys, F.pVideo);
}

static void DrawFiles (const TRMLook &L, const TEmuUIFrame &F, const emu_outer_t &O, const TEmuOuterView &V, int nActive)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	int y = EmuOuterHeader (L, O, nActive) + C (L, 8, 30);
	const int w = S.nWidth - 2 * L.nPad, nLine = T.nHeight + C (L, 2, 8);
	RMText (S, L.nPad, y, "FILE COMMANDER", T, RMLookCyan, RMLookBack, w);
	y += nLine + C (L, 4, 14);
	static const char *const Lines[] = {
		"Copy, move and delete the card's files.", 0};
	const char *const *pLines = V.pFilesLines != 0 ? V.pFilesLines : Lines;
	for (int i = 0; pLines[i] != 0; i++, y += nLine)
	{
		RMText (S, L.nPad, y, pLines[i], T, RMLookText, RMLookBack, w);
	}
	y += C (L, 6, 24);
	static const char *const Keys[][2] = {
		{"ENTER, A", "open File Commander"}, {"F10, HOME HELD", "back here"}, {"F1", "its keys, inside"}, {0, 0}};
	const int kx = L.nPad + RMTextWidth ("F10, HOME HELD", T) + C (L, 12, 30);
	for (int i = 0; Keys[i][0] != 0; i++, y += nLine)
	{
		RMText (S, L.nPad, y, Keys[i][0], T, RMLookCyan, RMLookBack);
		RMText (S, kx, y, Keys[i][1], T, RMLookText, RMLookBack, S.nWidth - kx - L.nPad);
	}
	if (F.pMessage != 0) RMLookStatusLine (L, "FILES", F.pMessage, RMLookFolder);
	else RMLookStatusLine (L, "FILES", "SD card");
	static const char *const Foot[] = {"ENTER", "open", "CTRL < >", "section", "ESC", "launcher", 0};
	static const char *const FootAlone[] = {"ENTER", "open", "CTRL < >", "section", 0};
	RMLookFooter (L, F.bLaunched ? Foot : FootAlone, F.pVideo);
}

static void DrawSettings (const TRMLook &L, const TEmuUIFrame &F, const emu_outer_t &O, TEmuOuterView &V, int nActive)
{
	const int y = EmuOuterHeader (L, O, nActive) + C (L, 4, 16);
	RMLookSettingsBody (L, y, V.pSettings, V.nSettings, V.nSetSel);
	std::string Left;
	bool bChange = false;
	if (V.nSetSel >= 0 && V.nSetSel < V.nSettings)
	{
		const TRMLookSetting &R = V.pSettings[V.nSetSel];
		Left = std::string (R.pLabel) + ": " + (R.pValue != 0 ? R.pValue : "");
		bChange = R.bChange;
	}
	if (F.pMessage != 0) RMLookStatusLine (L, Left.c_str (), F.pMessage, RMLookFolder);
	else RMLookStatusLine (L, Left.c_str (), V.pSetRight != 0 ? V.pSetRight : "", V.bSetAsk ? RMLookFolder : RMLookDim);
	static const char *const KeysChange[] = {"UP DOWN", "choose", "< >", "change", "CTRL < >", "section", 0};
	static const char *const KeysSection[] = {"UP DOWN", "choose", "CTRL < >", "section", "ESC", "launcher", 0};
	static const char *const KeysAlone[] = {"UP DOWN", "choose", "CTRL < >", "section", 0};
	RMLookFooter (L, bChange ? KeysChange : F.bLaunched ? KeysSection : KeysAlone, F.pVideo);
}

// INPUT: rminputui's section, every app's; the machine's own rows (BUTTONS) after the devices
static void DrawInput (const TRMLook &L, const TEmuUIFrame &F, const emu_outer_t &O, int nActive)
{
	const int y = EmuOuterHeader (L, O, nActive) + C (L, 3, 8);
	if (F.pInput == 0 || F.pInputState == 0) return;
	RMInputDraw (L, y, *F.pInput, F.pInputState);
	if (F.pMessage != 0) RMLookStatusLine (L, "INPUT", F.pMessage, RMLookFolder);	// the platform's line over the section's
	RMLookFooter (L, RMInputFooter (*F.pInput, *F.pInputState, F.bLaunched), F.pVideo);
}

// NETWORK: rmnetui's section, every app's; the platform's line (a message) in place of the footer's keys
static void DrawNetwork (const TRMLook &L, const TEmuUIFrame &F, const emu_outer_t &O, int nActive)
{
	EmuOuterHeader (L, O, nActive);
	if (F.pNet == 0)
	{
		RMText (L.S, L.nPad, L.nHead + RMLookC (L, 8, 30), "No network in this app.", *L.pText, RMLookDim, RMLookBack);
		return;
	}
	RMNetDraw (RMNetLayout (L), *F.pNet);
	if (F.pMessage != 0)
	{
		const char *const Say[] = {"", F.pMessage, 0};
		RMLookFooter (L, Say, F.pVideo);
		return;
	}
	RMLookFooter (L, RMNetFooter (*F.pNet, F.bLaunched), F.pVideo);
}

// ABOUT of an app published on GitHub (a version): as MetalNext's, under the name: the
// version and build, what it is, the project, the copyright, where the program and its source are, the GPL's notice,
// then the credits (about[] past the first line)
static void DrawAboutPublished (const TRMLook &L, const TEmuUIFrame &F, const emu_outer_t &O, int y)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &M = *L.pSmall;
	char Version[64], Source[128];
	snprintf (Version, sizeof Version, "Version %s (build %s)", O.version, F.pBuild != 0 ? F.pBuild : "");
	snprintf (Source, sizeof Source, "The program and its source code: %s", O.source != 0 ? O.source : "");
	// too long for composite's 720: its words end the copyright's line, the address alone below (no
	// line more, NTSC's 480 are full)
	const bool bSplit = O.source != 0 && RMTextWidth (Source, T) > S.nWidth - 2 * L.nPad;
	const char *const Lines[] = {Version, O.about[0] != 0 ? O.about[0] : "", "Part of Retro Metal Project",
				     bSplit ? "\xA9 2026 David Programa. The program and its source code:" : "\xA9 2026 David Programa",
				     bSplit ? O.source : O.source != 0 ? Source : 0, 0};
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
	for (int i = 1; i < EMU_OUTER_ABOUT && O.about[i] != 0; i++)
	{
		y += C (L, 3, 16);
		y = RMLookParagraph (L, y, w, O.about[i], M, RMLookDim);
	}
	const char *pName = O.title != 0 ? O.title : O.name;
	char Where[96];
	snprintf (Where, sizeof Where, "%s, %s", F.pBoard != 0 ? F.pBoard : "", F.bLaunched ? "launched" : "standalone");
	if (F.pMessage != 0) RMLookStatusLine (L, pName, F.pMessage, RMLookFolder);
	else RMLookStatusLine (L, pName, Where);
	static const char *const Keys[] = {"ENTER", "info", "CTRL < >", "section", "ESC", "launcher", 0};
	static const char *const KeysAlone[] = {"ENTER", "info", "CTRL < >", "section", 0};
	RMLookFooter (L, F.bLaunched ? Keys + (F.pInfo != 0 ? 0 : 2) : KeysAlone + (F.pInfo != 0 ? 0 : 2), F.pVideo);
}

static void DrawAbout (const TRMLook &L, const TEmuUIFrame &F, const emu_outer_t &O, int nActive)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &M = *L.pSmall;
	int y = EmuOuterHeader (L, O, nActive) + C (L, 6, 36);
	// the name in big letters, the decoration beside it
	const int k = L.bComposite ? 2 : RMLookBig (L), tw = RMTextWidth (O.name, *L.pTitle) * k, th = L.pTitle->nHeight * k;
	const int gap = C (L, 8, 24), dw = RMLookDecoWidth (&O.deco, th), nx = (S.nWidth - tw - gap - dw) / 2;
	RMTextScaled (S, nx, y, O.name, *L.pTitle, k, RMLookHeadText, RMLookBack);
	RMLookDecorate (S, &O.deco, nx + tw + gap + dw, y, th, RMLookBack);
	y += th + C (L, 6, 24);
	if (O.version != 0)
	{
		DrawAboutPublished (L, F, O, y);
		return;
	}
	char Version[64];
	snprintf (Version, sizeof Version, "RetroMetal build %s", F.pBuild != 0 ? F.pBuild : "");
	RMText (S, (S.nWidth - RMTextWidth (Version, T)) / 2, y, Version, T, RMLookDim, RMLookBack);
	y += T.nHeight + C (L, 1, 6);
	const int w = S.nWidth - 2 * L.nPad - C (L, 0, 160);
	for (int i = 0; i < EMU_OUTER_ABOUT && O.about[i] != 0; i++)
	{
		if (i == 0)
		{
			RMText (S, (S.nWidth - RMTextWidth (O.about[0], T)) / 2, y, O.about[0], T, RMLookText, RMLookBack);
			y += T.nHeight + C (L, 3, 16);
			continue;
		}
		y = RMLookParagraph (L, y, w, O.about[i], M, i == 1 ? RMLookText : RMLookDim) + C (L, 3, 16);
	}
	char Where[96];
	snprintf (Where, sizeof Where, "%s, %s", F.pBoard != 0 ? F.pBoard : "", F.bLaunched ? "launched" : "standalone");
	if (F.pMessage != 0) RMLookStatusLine (L, O.name, F.pMessage, RMLookFolder);
	else RMLookStatusLine (L, O.name, Where);
	static const char *const Keys[] = {"ENTER", "info", "CTRL < >", "section", "ESC", "launcher", 0};
	static const char *const KeysAlone[] = {"ENTER", "info", "CTRL < >", "section", 0};
	RMLookFooter (L, F.bLaunched ? Keys + (F.pInfo != 0 ? 0 : 2) : KeysAlone + (F.pInfo != 0 ? 0 : 2), F.pVideo);
}

// ABOUT's technical page: the platform's rows in NETWORK's look, headings in amber
// with a rule, LABEL (dim) and value; two columns, a group kept whole in one (the next column when it doesn't fit)
static void DrawInfo (const TRMLook &L, const TEmuUIFrame &F, const emu_outer_t &O, int nActive)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	const int yTop = EmuOuterHeader (L, O, nActive) + C (L, 4, 16);
	const int yEnd = S.nHeight - L.nFoot - RMLookStatusH (L) - C (L, 2, 8);
	const int nRow = T.nHeight + C (L, 1, 6);
	const int nCols = 2, gap = C (L, 8, 24);
	const int cw = (S.nWidth - 2 * L.nPad - (nCols - 1) * gap) / nCols;
	const int nLabel = 11;					// the label's column, in characters: "TEMPERATURE"
	int col = 0, y = yTop;
	for (int i = 0; i < F.pInfo->nRows && col < nCols; )
	{
		int n = 1;					// this group's rows: its heading and the rows up to the next
		while (i + n < F.pInfo->nRows && F.pInfo->pRows[i + n].pHeading == 0) n++;
		const int h = n * nRow + (y > yTop ? nRow / 2 : 0);
		if (y > yTop && y + h > yEnd && col + 1 < nCols)
		{
			col++;
			y = yTop;
		}
		else if (y > yTop)
		{
			y += nRow / 2;
		}
		const int x = L.nPad + col * (cw + gap);
		for (int k = 0; k < n && y + nRow <= yEnd; k++, y += nRow)
		{
			const TEmuInfoRow &R = F.pInfo->pRows[i + k];
			if (R.pHeading != 0)
			{
				const int w = RMText (S, x, y, R.pHeading, T, RMLookFolder, RMLookBack);
				RMFill (S, x + w + T.nWidth, y + T.nHeight / 2, cw - w - T.nWidth, 1, RMLookEdge);
				continue;
			}
			RMText (S, x + T.nWidth, y, R.pLabel != 0 ? R.pLabel : "", T, RMLookDim, RMLookBack, nLabel * T.nWidth);
			RMText (S, x + (nLabel + 2) * T.nWidth, y, R.pValue != 0 ? R.pValue : "-", T, RMLookText, RMLookBack,
				cw - (nLabel + 2) * T.nWidth);
		}
		i += n;
	}
	char Where[96];
	snprintf (Where, sizeof Where, "%s, %s", F.pBoard != 0 ? F.pBoard : "", F.bLaunched ? "launched" : "standalone");
	if (F.pMessage != 0) RMLookStatusLine (L, O.name, F.pMessage, RMLookFolder);
	else RMLookStatusLine (L, "TECHNICAL INFO", Where);
	static const char *const Keys[] = {"ENTER", "about", "CTRL < >", "section", "ESC", "launcher", 0};
	static const char *const KeysAlone[] = {"ENTER", "about", "CTRL < >", "section", 0};
	RMLookFooter (L, F.bLaunched ? Keys : KeysAlone, F.pVideo);
}

void EmuOuterDraw (const TEmuUIFrame &F, const emu_outer_t &O, TEmuOuterView &V)
{
	const TRMLook L = EmuOuterLook (F, O);
	RMFill (F.Full, 0, 0, F.Full.nWidth, F.Full.nHeight, RMLookBack);
	switch (EmuOuterSection (O, V.nSection))
	{
	case EmuOuterFiles:	DrawFiles (L, F, O, V, V.nSection);	break;
	case EmuOuterInput:	DrawInput (L, F, O, V.nSection);		break;
	case EmuOuterNetwork:	DrawNetwork (L, F, O, V.nSection);	break;
	case EmuOuterSettings:	DrawSettings (L, F, O, V, V.nSection);	break;
	case EmuOuterAbout:
		if (V.nAboutPage == 1 && F.pInfo != 0) DrawInfo (L, F, O, V.nSection);
		else if (V.pAbout != 0) V.pAbout (L, F, V.nSection, V.pContext);
		else DrawAbout (L, F, O, V.nSection);
		break;
	default:		DrawList (L, F, O, V);			break;
	}
	if (V.pOver != 0) V.pOver (L, F, V.pContext);		// a machine's question over the section
	if (F.pKeep != 0)
	{
		RMLookKeep (L, F.pKeep->pMode, F.pKeep->pOld, F.pKeep->nSeconds, F.pKeep->nTotal);
	}
	if (F.bComposite)
	{
		const TRMSurface &S = L.S;
		RMExtendMargins (F.Full, (int) ((S.pPixels - F.Full.pPixels) % F.Full.nPitch),
				 (int) ((S.pPixels - F.Full.pPixels) / F.Full.nPitch));
	}
}

void EmuOuterMenu (const TEmuUIFrame &F, const emu_outer_t &O, const TEmuMenuModel &M, int *pRect)
{
	const TRMLook L = EmuOuterLook (F, O);
	static const char *const Keys[] = {"ENTER", "choose", "< >", "change", "F12", "back", 0};
	int P[4] = {0, 0, 0, 0}, D[4] = {0, 0, 0, 0};
	RMLookMenu (L, M.pGame, reinterpret_cast<const TRMLookMenuRow *> (M.pRows), M.nRows, M.nSelected, M.pNote, Keys, P);
	if (F.pKeep != 0)
	{
		RMLookKeep (L, F.pKeep->pMode, F.pKeep->pOld, F.pKeep->nSeconds, F.pKeep->nTotal, D);
	}
	if (pRect != 0)
	{
		const TRMSurface &S = L.S;
		const int ox = (int) ((S.pPixels - F.Full.pPixels) % F.Full.nPitch), oy = (int) ((S.pPixels - F.Full.pPixels) / F.Full.nPitch);
		pRect[0] = ox + P[0], pRect[1] = oy + P[1], pRect[2] = P[2], pRect[3] = P[3];
		pRect[4] = ox + D[0], pRect[5] = oy + D[1], pRect[6] = D[2], pRect[7] = D[3];
	}
}

void EmuOuterControls (const TEmuUIFrame &F, const emu_outer_t &O, int nPage)
{
	std::vector<TRMLookControlPage> Pages;
	std::vector<std::vector<TRMLookControl>> Rows (O.ncontrols);
	for (int p = 0; p < O.ncontrols; p++)
	{
		for (const emu_control_t *c = O.controls[p].rows; c->key != 0; c++) Rows[p].push_back ({c->key, c->does});
		Rows[p].push_back ({0, 0});
		Pages.push_back ({O.controls[p].name, Rows[p].data ()});
	}
	static const char *const Keys[] = {"< >", "page", "F12, ESC", "back to the menu", 0};
	RMLookControls (EmuOuterLook (F, O), Pages.data (), (int) Pages.size (), nPage, Keys);
}


// ---- the outer screen's controller (a class, MetalNext's screens derived from it): emu_ui's
// functions over a machine's description, MetalNext's nxui.cpp made general
#include <algorithm>
#include <stdlib.h>
#include <strings.h>
#include "rmkeys.h"
#ifdef EMU_RMNET
#include "rmfileserver.h"
#endif

static TRMBrowseCard s_Card;
static void (*s_pFilesRun) (const TEmuUIHost &rHost);
static CEmuOuter *s_pBase;			// the machine's (emu_outer_ui): every machine's but MetalNext's

void EmuOuterSet (const emu_outer_t *pOuter, bool (*pRelease) (const char *pPath, char Tag[8], char Info[64], bool *pMarked))
{
	delete s_pBase;
	s_pBase = pOuter != 0 ? new CEmuOuter (pOuter) : 0;
	if (s_pBase != 0) s_pBase->SetRelease (pRelease);
}

void EmuOuterSetCard (const TRMBrowseCard &rCard)		{ s_Card = rCard; }
void EmuOuterSetFiles (void (*pRun) (const TEmuUIHost &rHost))	{ s_pFilesRun = pRun; }
TRMBrowseCard EmuOuterCard (void)				{ return s_Card; }

CEmuOuter::CEmuOuter (const emu_outer_t *pOuter)
:	m_pOuter (pOuter),
	m_nSection (0),
	m_nSetSel (0),
	m_bAskExit (false),
	m_bRecalled (false),
	m_pRelease (0)
{
	for (int i = 0; i < pOuter->nlists; i++)
	{
		m_Lists.emplace_back (pOuter->lists[i].exts);
		if (pOuter->state_ext != 0) m_Lists.back ().StateExt = pOuter->state_ext;	// RaspMetal
	}
#ifdef EMU_RMNET
	// RaspMetal: the file server's page in the machine's name, title and decoration; PLAY ON THE PI for
	// the kinds its lists show. Here, as every machine's screens are made from their description, MetalNext's own too
	static const char *s_Play[17];
	unsigned nPlay = 0;
	for (int l = 0; l < pOuter->nlists && l < EMU_OUTER_LISTS; l++)
	{
		for (const char *const *pp = pOuter->lists[l].exts; pp != 0 && *pp != 0 && nPlay < 16; pp++)
		{
			bool bSeen = false;
			for (unsigned k = 0; k < nPlay; k++) bSeen |= strcasecmp (s_Play[k], *pp) == 0;
			if (!bSeen) s_Play[nPlay++] = *pp;
		}
	}
	s_Play[nPlay] = 0;
	const TFilesApp App = {pOuter->name, pOuter->title != 0 ? pOuter->title : pOuter->name, &pOuter->deco, s_Play,
			       pOuter->version};
	CFilesServer::SetApp (App);
#endif
}

// ---- the hooks, every machine's
const char *const *CEmuOuter::IgnoreFiles (void)
{
	static const char *const Files[] = {"ignore.txt", 0};		// the card's, every app's
	return Files;
}

const char *CEmuOuter::HiddenNote (void)		{ return "SD:/ignore.txt"; }
std::string CEmuOuter::RememberPath (void)
{
	return std::string (m_pOuter->lists[0].dir) + "/" + (m_pOuter->file_prefix != 0 ? m_pOuter->file_prefix : "") + "screens.txt";
}
std::string CEmuOuter::RememberKey (unsigned nList)	{ return "list" + std::to_string (nList); }
const char *CEmuOuter::RememberHeader (void)	{ return "RetroMetal emu_platform: the outer screen's folders and section"; }
const char *const *CEmuOuter::ListKeys (unsigned nList)	{ (void) nList; return 0; }

void CEmuOuter::RowLook (unsigned nList, const std::string &rDir, const TRMBrowseRow &R, std::string &rKind, uint32_t &rInk,
			 uint32_t &rKindInk)
{
	(void) nList;
	rKindInk = 0;
	if (R.bDir)
	{
		rKind = R.Name == ".." ? "UP" : "FOLDER";
		rInk = RMLookFolder;
		return;
	}
	const TRelease &Rel = Release (RMBrowseJoin (rDir, R.Name));
	rKind = Rel.Tag;
	rInk = RMLookText;
	if (Rel.bMarked) rKindInk = RMLookFolder;
}

std::string CEmuOuter::Describe (unsigned nList, const std::string &rDir, const TRMBrowseRow &R)
{
	(void) nList;
	if (R.bDir) return R.Name == ".." ? "the folder above" : "folder";
	const TRelease &Rel = Release (RMBrowseJoin (rDir, R.Name));
	std::string s = !Rel.Info.empty () ? Rel.Info : "a game";
	if (R.bBattery) s += ", battery save";
	if (R.nSaves > 0) s += R.nSaves == 1 ? ", 1 save" : ", " + std::to_string (R.nSaves) + " saves";
	return s;
}

// ---- for the hooks
void CEmuOuter::ReadIgnore (void)	{ m_Ignore.Read (s_Card, IgnoreFiles ()); }

void CEmuOuter::Read (unsigned nList, const std::string &rSelect)
{
	m_Lists[nList].Read (s_Card, m_Ignore, rSelect);
}

bool CEmuOuter::Exists (const std::string &rPath) const
{
	FILE *f = s_Card.Host != 0 ? fopen (s_Card.Host (rPath).c_str (), "rb") : 0;
	if (f != 0) fclose (f);
	return f != 0;
}

bool CEmuOuter::Listable (const std::string &rDir) const
{
	std::vector<TRMBrowseEntry> All;
	return s_Card.List != 0 && s_Card.List (rDir, All);
}

void CEmuOuter::Remember (void)
{
	if (s_Card.Host == 0) return;
	FILE *f = fopen (s_Card.Host (RememberPath ()).c_str (), "w");
	if (f == 0) return;
	fprintf (f, "# %s\n", RememberHeader ());
	for (unsigned i = 0; i < m_Lists.size (); i++) fprintf (f, "%s=%s\n", RememberKey (i).c_str (), m_Lists[i].Dir.c_str ());
	fprintf (f, "section=%d\n", m_nSection);
	fclose (f);
}

void CEmuOuter::Recall (void)
{
	FILE *f = s_Card.Host != 0 ? fopen (s_Card.Host (RememberPath ()).c_str (), "r") : 0;
	m_bRecalled = f != 0;
	char Line[300];
	while (f != 0 && fgets (Line, sizeof Line, f) != 0)
	{
		char *p = strchr (Line, '\n');
		if (p != 0) *p = '\0';
		if (strncmp (Line, "section=", 8) == 0)
		{
			m_nSection = std::min (std::max (atoi (Line + 8), 0), Sections () - 1);
			continue;
		}
		for (unsigned i = 0; i < m_Lists.size (); i++)
		{
			const std::string Key = RememberKey (i) + "=";
			if (strncmp (Line, Key.c_str (), Key.size ()) == 0) m_Lists[i].Dir = RMBrowseCardPath (Line + Key.size ());
		}
	}
	if (f != 0) fclose (f);
}

#define MANY_ROWS	256			// a folder with more rows shows no release tags

const CEmuOuter::TRelease &CEmuOuter::Release (const std::string &rPath)
{
	auto it = m_Releases.find (rPath);
	if (it != m_Releases.end ()) return it->second;
	static const TRelease None = {"", "", false};
	if (m_bManyRows) return None;		// FatFs searches the folder from its start at each open: too slow here
	TRelease R = {"", "", false};
	char Tag[8] = "", Info[64] = "";
	bool bMarked = false;
	if (m_pRelease != 0 && s_Card.Host != 0 && m_pRelease (s_Card.Host (rPath).c_str (), Tag, Info, &bMarked))
	{
		R = {Tag, Info, bMarked};
	}
	return m_Releases[rPath] = R;
}

int CEmuOuter::Start (const std::string &rPath, char *pStart, size_t nStart)
{
	snprintf (pStart, nStart, "%s", rPath.c_str ());
	Remember ();
	return EmuUIStart;
}

void CEmuOuter::AboutStub (const TRMLook &rLook, const TEmuUIFrame &rFrame, int nActive, void *pContext)
{
	static_cast<CEmuOuter *> (pContext)->DrawAbout (rLook, rFrame, nActive);
}

void CEmuOuter::OverStub (const TRMLook &rLook, const TEmuUIFrame &rFrame, void *pContext)
{
	static_cast<CEmuOuter *> (pContext)->DrawOver (rLook, rFrame);
}

// ---- emu_ui's
int CEmuOuter::Open (const char *pLast, bool bStay, char *pStart, size_t nStart)
{
	(void) bStay, (void) pStart, (void) nStart;
	ReadIgnore ();
	m_pMissing = Missing ();
	m_nSection = 0;
	for (unsigned i = 0; i < m_Lists.size (); i++)
	{
		m_Lists[i].Dir = m_pOuter->lists[i].dir;
		m_Lists[i].bRead = false;
	}
	Recall ();
	for (unsigned i = 0; i < m_Lists.size (); i++)
	{
		if (!Listable (m_Lists[i].Dir)) m_Lists[i].Dir.clear ();	// gone, or never made: the card's root
	}
	// the last game selected, nothing started
	const std::string Last = RMBrowseCardPath (pLast != 0 ? pLast : "");
	if (!Last.empty () && Exists (Last))
	{
		unsigned n = 0;
		while (n + 1 < m_Lists.size () && !m_Lists[n].Shown (Last)) n++;
		if (!m_bRecalled) m_nSection = (int) n;
		m_Lists[n].Dir = RMBrowseParent (Last);
		Read (n, Last.substr (Last.rfind ('/') == std::string::npos ? 0 : Last.rfind ('/') + 1));
	}
	return EmuUINone;
}

static std::string SizeText (unsigned long long n)
{
	char p[24];
	if (n >= 1024ull * 1024 * 1024) snprintf (p, sizeof p, "%llu.%llu GB", n >> 30, (n & ((1ull << 30) - 1)) * 10 >> 30);
	else if (n >= 1024 * 1024) snprintf (p, sizeof p, "%llu.%llu MB", n >> 20, (n & ((1 << 20) - 1)) * 10 >> 20);
	else snprintf (p, sizeof p, "%llu KB", (n + 1023) / 1024);
	return p;
}

// SETTINGS' rows: pSettings' indices [*pLo, *pHi), past INPUT's own (in INPUT's section),
// HIDDEN last (index nSettings)
static void RowRange (const TEmuUIFrame &F, int *pLo, int *pHi)
{
	*pLo = F.nInput < F.nSettings ? F.nInput : F.nSettings;
	*pHi = F.nSettings + 1;
}

// INPUT's model: the machine's own rows, pSettings' first nInput, after the devices under the machine's name
void CEmuOuter::InputApp (const TEmuUIFrame &F)
{
	if (F.pInput == 0) return;
	m_InputApp.clear ();
	const int n = F.nInput < F.nSettings ? F.nInput : F.nSettings;
	for (int i = 0; i < n; i++)
	{
		const TEmuUISetting &R = F.pSettings[i];
		m_InputApp.push_back ({R.pLabel, R.pValue, R.pNote, R.bChange, false});
	}
	F.pInput->pAppHeading = n > 0 ? m_pOuter->name : 0;
	F.pInput->pAppRows = n > 0 ? m_InputApp.data () : 0;
	F.pInput->nAppRows = n;
}

void CEmuOuter::Draw (const TEmuUIFrame &rFrame)
{
	TEmuUIFrame F = rFrame;
	// the card changed (the file server, File Commander): the lists read again, before the one shown is read below (
	//checked after it, the list on screen stayed as it was until the next key)
	if (F.nCardChanges != m_nCardSeen)
	{
		m_nCardSeen = F.nCardChanges;
		for (unsigned i = 0; i < m_Lists.size (); i++) m_Lists[i].bRead = false;
		m_pMissing = Missing ();	// the user's files put there
	}
	TEmuOuterView V = {};
	V.nSection = m_nSection;
	if (SectionKind () != EmuOuterAbout) m_nAboutPage = 0;	// ABOUT opens on its first page
	V.nAboutPage = F.pInfo != 0 ? m_nAboutPage : 0;
	if (F.pInfo != 0) F.pInfo->bShown = V.nAboutPage == 1;
	V.pFilesLines = FilesLines ();
	V.pAbout = DrawsAbout () ? AboutStub : 0;
	V.pOver = OverStub;
	V.pContext = this;
	// a list's rows
	std::vector<std::string> Names, Kinds, Notes, Sizes;
	std::vector<TRMLookRow> Rows;
	std::string Where, Left, Right;
	int nTop = 0;
	if (m_nSection < (int) m_Lists.size ())
	{
		const unsigned nList = (unsigned) m_nSection;
		CRMBrowseList &rL = m_Lists[nList];
		if (!rL.bRead) Read (nList);
		const size_t n = rL.Rows.size ();
		Names.resize (n); Kinds.resize (n); Notes.resize (n); Sizes.resize (n); Rows.resize (n);
		// only the rows that can show (RMLookListBody's scroll, a screen's worth of rows): a row's look may open its
		// file, and every row's took minutes in a folder of thousands
		const TRMLook L = EmuOuterLook (F, *m_pOuter);
		const int nMost = L.nRow > 0 ? L.S.nHeight / L.nRow : (int) n;
		const int nFirst = std::max (0, rL.nSel < rL.nTop ? rL.nSel : std::max (rL.nTop, rL.nSel - nMost + 1));
		m_bManyRows = n > MANY_ROWS;
		for (size_t i = (size_t) nFirst; i < n && i < (size_t) (nFirst + nMost); i++)
		{
			const TRMBrowseRow &R = rL.Rows[i];
			uint32_t Ink, KindInk;
			RowLook (nList, rL.Dir, R, Kinds[i], Ink, KindInk);
			Names[i] = R.Name + (R.bDir && R.Name != ".." ? "/" : "");
			if (R.nSaves > 0) Notes[i] = std::to_string (R.nSaves) + (R.nSaves == 1 ? " SAVE" : " SAVES");
			if (!R.bDir) Sizes[i] = SizeText (R.nBytes);
			Rows[i] = {Names[i].c_str (), Ink, Kinds[i].c_str (), R.nSaves > 0 ? Notes[i].c_str () : 0, RMLookCyan,
				   R.bDir ? 0 : Sizes[i].c_str (), KindInk};
		}
		Where = "SD:/" + rL.Dir + (rL.Dir.empty () ? "" : "/");
		Left = Where;				// the selected entry in full, what it is
		if (n > 0)
		{
			Left = "SD:/" + rL.Selected ();
			Right = rL.bReadable ? Describe (nList, rL.Dir, rL.Rows[rL.nSel]) : "This folder can't be read.";
		}
		nTop = rL.nTop;
		V.pWhere = Where.c_str ();
		V.pRows = Rows.data ();
		V.nRows = (int) n;
		V.nSel = rL.nSel;
		V.pTop = &nTop;
		V.pSelLeft = Left.c_str ();
		V.pSelRight = Right.c_str ();
		V.pEmpty = rL.bReadable ? 0 : "This folder can't be read.";
		V.pListKeys = ListKeys (nList);
		V.pNotice = m_pMissing;
		if (!m_Note.empty ()) F.pMessage = m_Note.c_str ();	// the lists' line before the platform's
	}
	// SETTINGS: the platform's rows, then HIDDEN
	std::vector<TRMLookSetting> Set;
	char Hidden[64];
	snprintf (Hidden, sizeof Hidden, "%d built in, %d in ignore.txt", m_Ignore.BuiltIn (), m_Ignore.User ());
	for (int i = 0; i < F.nSettings; i++)
	{
		const TEmuUISetting &R = F.pSettings[i];
		Set.push_back ({R.pLabel, R.pValue, R.pNote, R.bChange, R.bGap});
	}
	Set.push_back ({"HIDDEN", Hidden, HiddenNote (), false, true});
	int lo = 0, hi = 0;			// SETTINGS' rows (HIDDEN last)
	RowRange (F, &lo, &hi);
	if (SectionKind () == EmuOuterSettings)
	{
		if (m_nSetSel < lo || m_nSetSel >= hi) m_nSetSel = lo;
		if (lo < hi && lo < (int) Set.size ()) Set[(size_t) lo].bGap = false;	// a section's first row: no gap above
	}
	V.pSettings = Set.data () + lo;
	V.nSettings = hi - lo;
	V.nSetSel = m_nSetSel - lo;
	if (m_nSetSel < F.nSettings)
	{
		const TEmuUISetting &R = F.pSettings[m_nSetSel];
		V.bSetAsk = R.pAsk != 0;
		V.pSetRight = R.pAsk != 0 ? R.pAsk : R.bChange ? "< > change" : "";
	}
	else
	{
		V.pSetRight = "one name per line, * matches anything";
	}
	if (m_bAskExit) F.pMessage = "ESC again: exit to the launcher";
	InputApp (F);				// INPUT, the platform's loop told whether it shows
	if (F.pInputState != 0) F.pInputState->bShown = SectionKind () == EmuOuterInput;
	if (F.pNet != 0) F.pNet->bShown = SectionKind () == EmuOuterNetwork;
	EmuOuterDraw (F, *m_pOuter, V);
	if (m_nSection < (int) m_Lists.size ()) m_Lists[m_nSection].nTop = nTop;
}

int CEmuOuter::Key (unsigned nKey, const TEmuUIFrame &F, TEmuUIAct &rAct)
{
	m_Note.clear ();
	const bool bAsked = m_bAskExit;
	m_bAskExit = false;				// asked: anything but Esc again says no
	if (KeyOver (nKey)) return EmuUINone;		// a machine's question over the screen took it
	const int nSections = Sections ();
	const bool bRows = SectionKind () == EmuOuterSettings;
	int lo = 0, hi = 0;
	RowRange (F, &lo, &hi);
	if (bRows && (m_nSetSel < lo || m_nSetSel >= hi)) m_nSetSel = lo;
	// the selection leaving a platform's setting (another row, another section): a choice not applied there goes back
	//
	auto Leave = [&] (int nFrom)
	{
		const bool bRowsNow = SectionKind () == EmuOuterSettings;
		if (bRowsNow && nFrom == m_nSetSel) return (int) EmuUINone;
		if (nFrom < 0 || nFrom >= F.nSettings) return (int) EmuUINone;
		rAct.nRow = nFrom;
		rAct.nDelta = 0;
		return (int) EmuUILeave;
	};
	// INPUT: rminputui's keys first (all of them in ASSIGN and the TESTs); what its main view leaves (Esc, the
	// section keys) below. The machine's own rows are pSettings' first
	if (SectionKind () == EmuOuterInput && F.pInput != 0 && F.pInputState != 0)
	{
		InputApp (F);
		const TRMInputAction A = RMInputKey (*F.pInput, F.pInputState, nKey);
		if (A.Kind == RMInputActApp)
		{
			rAct.nRow = A.nIndex;
			rAct.nDelta = A.nDelta;
			return EmuUISetting;
		}
		if (A.Kind != RMInputActUnhandled)
		{
			rAct.Input = A;
			return A.Kind == RMInputActNone ? EmuUINone : EmuUIInput;
		}
	}
	// NETWORK: every key to the platform's rmnetui_pi but, in its main view, Esc and the section keys
	if (SectionKind () == EmuOuterNetwork && F.pNet != 0)
	{
		const bool bSectionKey = nKey == RMKeyTab || nKey == RMKeyBackTab || nKey == RMKeyCtrlLeft || nKey == RMKeyCtrlRight;
		if (F.pNet->View != RMNetMain || (!bSectionKey && nKey != RMKeyEscape))
		{
			Remember ();		// NETWORK again after a restart (USE WI-FI, a network joined)
			rAct.nNetKey = nKey;
			return EmuUINet;
		}
	}
	// Ctrl+Left, Ctrl+Right, Tab and Shift+Tab (a pad's L1, R1) change the section; Left and Right are the
	// section's. INPUT and SETTINGS open on their top row
	if (nKey == RMKeyTab || nKey == RMKeyBackTab || nKey == RMKeyCtrlLeft || nKey == RMKeyCtrlRight)
	{
		const int nFrom = bRows ? m_nSetSel : -1;
		m_nSection = (m_nSection + (nKey == RMKeyTab || nKey == RMKeyCtrlRight ? 1 : nSections - 1)) % nSections;
		if (SectionKind () == EmuOuterSettings) m_nSetSel = lo;
		if (SectionKind () == EmuOuterInput && F.pInputState != 0)
		{
			F.pInputState->nSel = 0;
			F.pInputState->nTop = 0;
		}
		return Leave (nFrom);
	}
	// ABOUT: Enter switches between the machine's page and the technical page
	if (SectionKind () == EmuOuterAbout && nKey == RMKeyEnter && F.pInfo != 0)
	{
		m_nAboutPage = 1 - m_nAboutPage;
		return EmuUINone;
	}
	// Esc is back: up a folder in a list while there is one, else (launched) "ESC again: exit to the
	// launcher"; standalone it goes nowhere
	if (nKey == RMKeyEscape)
	{
		if (m_nSection < (int) m_Lists.size () && !m_Lists[(unsigned) m_nSection].Dir.empty () && m_pMissing == 0)
		{
			m_Lists[(unsigned) m_nSection].Up (s_Card, m_Ignore);
			return EmuUINone;
		}
		if (!F.bLaunched) return EmuUINone;
		if (bAsked) return EmuUILauncher;
		m_bAskExit = true;
		return EmuUINone;
	}
	if (bRows)			// up, down; left, right, Enter on SETTINGS' rows
	{
		const int nFrom = m_nSetSel;
		switch (nKey)
		{
		case RMKeyUp:		m_nSetSel = m_nSetSel > lo ? m_nSetSel - 1 : lo;			return Leave (nFrom);
		case RMKeyDown:		m_nSetSel = m_nSetSel + 1 < hi ? m_nSetSel + 1 : m_nSetSel;		return Leave (nFrom);
		case RMKeyHome:		m_nSetSel = lo;								return Leave (nFrom);
		case RMKeyEnd:		m_nSetSel = hi > lo ? hi - 1 : lo;					return Leave (nFrom);
		case RMKeyPageUp:		// a pad's left and right
		case RMKeyPageDown:
		case RMKeyLeft:
		case RMKeyRight:
		case RMKeyEnter:
			if (m_nSetSel < F.nSettings && (nKey == RMKeyEnter || F.pSettings[m_nSetSel].bChange))
			{
				rAct.nRow = m_nSetSel;
				rAct.nDelta = nKey == RMKeyPageUp || nKey == RMKeyLeft ? -1 : nKey == RMKeyPageDown || nKey == RMKeyRight ? 1 : 0;
				if (F.pSettings[m_nSetSel].bFollow && rAct.nDelta != 0)		// a pad moved: the selection with it
				{
					const int to = m_nSetSel + rAct.nDelta;
					if (to >= lo && to < hi && to < F.nSettings && F.pSettings[to].bFollow) m_nSetSel = to;
				}
				Remember ();		// the section again after a reboot (a video mode)
				return EmuUISetting;
			}
			return EmuUINone;
		default:
			return EmuUINone;
		}
	}
	if (SectionKind () == EmuOuterFiles)
	{
		if (nKey == RMKeyEnter && s_pFilesRun != 0)
		{
			Remember ();		// FILES again after a reboot (a video mode chosen inside)
			return EmuUIRun;
		}
		return EmuUINone;
	}
	if (m_nSection >= (int) m_Lists.size ())
	{
		return EmuUINone;
	}
	if (m_pMissing != 0)		// the notice in place of the list: ENTER looks again
	{
		if (nKey == RMKeyEnter) m_pMissing = Missing ();
		return EmuUINone;
	}
	const unsigned nList = (unsigned) m_nSection;
	CRMBrowseList &rL = m_Lists[nList];
	if (!rL.bRead) Read (nList);
	const int n = (int) rL.Rows.size (), page = 10;
	switch (nKey)
	{
	case RMKeyUp:		rL.nSel = rL.nSel > 0 ? rL.nSel - 1 : 0;		break;
	case RMKeyDown:		rL.nSel = rL.nSel + 1 < n ? rL.nSel + 1 : rL.nSel;	break;
	case RMKeyLeft:		// Left and Right page, as a pad's
	case RMKeyPageUp:	rL.nSel = std::max (rL.nSel - page, 0);			break;
	case RMKeyRight:
	case RMKeyPageDown:	rL.nSel = std::max (std::min (rL.nSel + page, n - 1), 0);	break;
	case RMKeyHome:		rL.nSel = 0;						break;
	case RMKeyEnd:		rL.nSel = std::max (n - 1, 0);				break;
	case RMKeyBackspace:	rL.Up (s_Card, m_Ignore);				break;
	case RMKeyEnter:
	{
		const std::string Path = n > 0 ? rL.Enter (s_Card, m_Ignore) : std::string ();
		if (!Path.empty () && StartCheck (Path)) return Start (Path, rAct.Start, sizeof rAct.Start);
		break;
	}
	default:
		ListKey (nKey, nList);
		break;
	}
	return EmuUINone;
}

void CEmuOuter::Menu (const TEmuUIFrame &F, const TEmuMenuModel &M, int *pRect)	{ EmuOuterMenu (F, *m_pOuter, M, pRect); }

void CEmuOuter::Progress (const TEmuUIFrame &F, const emu_progress_t &P)
{
	const TRMLook L = EmuOuterLook (F, *m_pOuter);
	if (P.percent < 0) RMLookNotice (L, P.heading, P.line, P.step, P.detail, P.footer, F.pBuild, F.pVideo);
	else RMLookProgress (L, P.heading, P.line, P.percent, P.step, P.detail, P.footer, F.pBuild, F.pVideo);
}

void CEmuOuter::Run (const TEmuUIHost &rHost)
{
	if (s_pFilesRun != 0) s_pFilesRun (rHost);
}

void CEmuOuter::Controls (const TEmuUIFrame &F, int nPage)	{ EmuOuterControls (F, *m_pOuter, nPage); }

// ---- emu_outer_ui: the machine's controller (EmuOuterSet's)
static int UIOpen (const char *pLast, bool bStay, char *pStart, size_t nStart)
{
	return s_pBase != 0 ? s_pBase->Open (pLast, bStay, pStart, nStart) : (int) EmuUINone;
}
static void UIDraw (const TEmuUIFrame &F)	{ if (s_pBase != 0) s_pBase->Draw (F); }
static int UIKey (unsigned nKey, const TEmuUIFrame &F, TEmuUIAct &rAct)
{
	return s_pBase != 0 ? s_pBase->Key (nKey, F, rAct) : (int) EmuUINone;
}
static void UIMenu (const TEmuUIFrame &F, const TEmuMenuModel &M, int *pRect)	{ if (s_pBase != 0) s_pBase->Menu (F, M, pRect); }
static void UIProgress (const TEmuUIFrame &F, const emu_progress_t &P)		{ if (s_pBase != 0) s_pBase->Progress (F, P); }
static void UIRun (const TEmuUIHost &rHost)					{ if (s_pBase != 0) s_pBase->Run (rHost); }
static void UIControls (const TEmuUIFrame &F, int nPage)			{ if (s_pBase != 0) s_pBase->Controls (F, nPage); }

// nControlsPages: the platform takes the description's (ncontrols) for a machine with one
extern "C" const struct emu_ui emu_outer_ui = {UIOpen, UIDraw, UIKey, UIMenu, UIProgress, UIRun, UIControls, 0};
