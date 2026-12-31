// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmlook: the look every app's screens share (MetalNext's, moved out of its nxui.cpp
// unchanged): the colours, the layout by output (the fonts, rows and safe areas of HDMI 720p, 1080p and composite), the
// header with its sections, the footer with the keys, the status line, a framed box with a title band, the KEEP dialog
// after a video switch, CONTROLS pages, a long load's progress and a notice, wrapped paragraphs.
//
// Each app gives its name (the header's and the boxes' title) and its decoration: what is drawn at the right end of every
// band (rmlookdeco.h: MetalNext's, the Spectrum 128's four stripes: each app's own, from its platform or game,
// drawn in code). Nothing here knows emu_platform: the launcher and the other apps draw with it too.
#ifndef RM_RMLOOK_H
#define RM_RMLOOK_H

#include "rmui.h"
#include "rmlookdeco.h"

static const uint32_t RMLookBack	= RMUI_RGB (0x13, 0x15, 0x18);
static const uint32_t RMLookBand	= RMUI_RGB (0x18, 0x1B, 0x1F);	// alternate rows, the status line
static const uint32_t RMLookText	= RMUI_RGB (0xD4, 0xD9, 0xE0);
static const uint32_t RMLookDim		= RMUI_RGB (0x7C, 0x84, 0x8E);
static const uint32_t RMLookHead	= RMUI_RGB (0x23, 0x27, 0x2D);	// the header and the boxes' title bands
static const uint32_t RMLookHeadText	= RMUI_RGB (0xE8, 0xEC, 0xF0);
static const uint32_t RMLookTabText	= RMUI_RGB (0x8A, 0x92, 0x9C);
static const uint32_t RMLookCyan	= RMUI_RGB (0x1F, 0xB8, 0xE8);	// the selection, the keys, the frames
static const uint32_t RMLookSelText	= RMUI_RGB (0x05, 0x0A, 0x10);
static const uint32_t RMLookFolder	= RMUI_RGB (0xF0, 0xB0, 0x30);	// folders, warnings, questions
static const uint32_t RMLookState	= RMUI_RGB (0x9C, 0xC8, 0x8C);
static const uint32_t RMLookFoot	= RMUI_RGB (0x0C, 0x0E, 0x10);
static const uint32_t RMLookPanel	= RMUI_RGB (0x1A, 0x1D, 0x22);
static const uint32_t RMLookEdge	= RMUI_RGB (0x2C, 0x31, 0x38);

struct TRMLook
{
	TRMSurface		S;		// the safe area, drawn into
	TRMSurface		Full;		// the whole frame (composite: the logical surface)
	bool			bComposite;	// the TV's frame (composite, HDMI 480p, 576p)
	bool			b50;		// a 50 Hz composite standard (288 lines)
	const TRMFont		*pTitle, *pText, *pSmall;
	int			nTitleScale;
	int			nRow, nHead, nFoot;
	int			nPad;		// the text's inset from the sides
	int			nMenuW;		// a menu panel's width
	const char		*pName;		// the app's, in the header and the boxes' titles: "METALNEXT"
	const rmlook_deco_t	*pDeco;		// its decoration, or 0
};

// The layout for a frame: HDMI 1280 x 720 or 1920 x 1080, or the TV's frame (composite's logical 720 x 240 or 288, twice
// that interlaced; HDMI 480p and 576p) with a CRT's margins (bOverscan) or a flat panel's
TRMLook RMLookLayout (const TRMSurface &rFull, bool bComposite, bool b50, bool bOverscan, const char *pName,
		      const rmlook_deco_t *pDeco);
// The decoration alone, at the right end of a band h rows high from y, ending at xRight, over nPaper; its width there
void RMLookDecorate (const TRMSurface &rSurface, const rmlook_deco_t *pDeco, int xRight, int y, int h, uint32_t nPaper);
int RMLookDecoWidth (const rmlook_deco_t *pDeco, int h);
// A picture's premultiplied pixels over what is drawn there
void RMLookPicture (const TRMSurface &rSurface, int x, int y, const rmlook_icon_t &rPicture);

inline int RMLookC (const TRMLook &L, int nComposite, int nHDMI)	{ return L.bComposite ? nComposite : nHDMI; }
// The big letters (a name, a notice's heading): the title font 2 times at 720p, 3 times at 1080p and on composite
inline int RMLookBig (const TRMLook &L)	{ return L.bComposite || L.S.nWidth >= 1920 ? 3 : 2; }

// The header: the app's name, the sections (the active one underlined; nActive < 0: none shown), the decoration, a cyan
// line under it. Returns the y under it
int RMLookHeader (const TRMLook &L, const char *const *pSections, int nSections, int nActive);
// The footer: pairs of key and what it does (pKeys: "ENTER", "start", ..., 0), pRight at the right (the video mode)
void RMLookFooter (const TRMLook &L, const char *const *pKeys, const char *pRight);
// The status line over the footer: the selection in full at the left, a note at the right
int RMLookStatusH (const TRMLook &L);
void RMLookStatusLine (const TRMLook &L, const char *pLeft, const char *pRight, uint32_t nRightInk = RMLookDim);

// A framed box: a cyan border outside x, y, w, h, the panel, a title band th rows high with pTitle (and pSecond after it,
// cut before the decoration; 0: none), the decoration, a cyan line under the band
void RMLookBox (const TRMLook &L, int x, int y, int w, int h, int th, const char *pTitle, uint32_t nTitleInk,
		const char *pSecond = 0, uint32_t nSecondInk = RMLookDim);

// rmvideo's question after a video switch (a dialog, in every app):
// the mode on the screen now in big letters, a bar running down with the seconds, what comes back, the keys. pRect
// (if given) gets the box's x, y, width and height in L.S
void RMLookKeep (const TRMLook &L, const char *pMode, const char *pOld, int nSeconds, int nTotal, int *pRect = 0);
// Every app's name and decoration but the launcher's, MetalNext's and the emulators' (their own code holds theirs), by its
// folder's id ("celeste"): upright stripes, chips for a palette.
// RMLookApp: 0 for an id not listed; RMLookApps: the list (the drafts' sheet)
struct TRMLookApp { const char *pId, *pName; rmlook_deco_t Deco; const char *pFrom; };
const TRMLookApp *RMLookApp (const char *pId);
const TRMLookApp *RMLookApps (int *pnApps);

// A screen of the look over an app's own picture (the KEEP dialog, our menu, CONTROLS), for rFrame as
// RMLookKeepOver's: RMLookOverBegin gives the look to draw with, on a copy in ordinary memory (a frame is Device memory,
// where a pixel a store is slow); RMLookOverEnd copies what was drawn into rFrame: pRect, a rectangle in L.S as
// RMLookMenu and RMLookKeep give it, or 0 for all of it (CONTROLS fills the screen)
TRMLook RMLookOverBegin (const TRMSurface &rFrame, int nRowsEach, bool bOverscan, const char *pName, const rmlook_deco_t *pDeco);
void RMLookOverEnd (const TRMSurface &rFrame, int nRowsEach, const TRMLook &L, const int *pRect);

// The KEEP dialog over an app's own picture, in the app's name and decoration. rFrame: the display's
// frame as the app draws it. nRowsEach 0: a frame at the display's size (HDMI 720p, 1080p), drawn in HDMI's letters;
// else a frame of TV size (composite, HDMI 480p and 576p) or a small one the GPU enlarges, drawn in 8 x 8 (16 x 8 at 480
// rows and more) on a logical surface of its rows / nRowsEach and copied in, each row nRowsEach times (composite
// progressive: 2). bOverscan: a CRT's margins (composite), else a flat panel's. Only the dialog's box is written; it is
// drawn again only when what it shows changes (once a second), else copied in again
void RMLookKeepOver (const TRMSurface &rFrame, int nRowsEach, bool bOverscan, const char *pName, const rmlook_deco_t *pDeco,
		     const char *pMode, const char *pOld, int nSeconds, int nTotal);

// CONTROLS: pages of keys and what they do, the page's name among them across the top, in bigger letters on HDMI (720p
// the title font, 1080p 24 x 12 twice); the whole frame. pKeys: the footer's pairs
struct TRMLookControl { const char *pKey, *pDoes; };		// a page ends with {0, 0}
struct TRMLookControlPage { const char *pName; const TRMLookControl *pRows; };
void RMLookControls (const TRMLook &L, const TRMLookControlPage *pPages, int nPages, int nPage, const char *const *pKeys);

// A long piece of work: the header, a heading in big letters, a line, a bar (nPercent 0-100), the step and a detail,
// pFooter and pBuild in the status line, pVideo at the footer's right; the whole frame
void RMLookProgress (const TRMLook &L, const char *pHeading, const char *pLine, int nPercent, const char *pStep,
		     const char *pDetail, const char *pFooter, const char *pBuild, const char *pVideo);
// A notice that must be read (the display on the wrong HDMI port): the heading in big letters, then the line, the step
// (amber) and the detail broken into balanced lines in letters twice the size; the whole frame
void RMLookNotice (const TRMLook &L, const char *pHeading, const char *pLine, const char *pStep, const char *pDetail,
		   const char *pFooter, const char *pBuild, const char *pVideo);
// RMLookNotice's body from y (under a header of the caller's: a section's notice, METALDORE's missing ROMs); each part may
// be 0. Returns the y under it
int RMLookNoticeBody (const TRMLook &L, int y, const char *pHeading, const char *pLine, const char *pStep, const char *pDetail);

// A list's body under the header (from y): pWhere and "n of N" on a line, then the rows that fit above the status line,
// alternate rows on the band's colour, the selection cyan, *pTop kept so it shows; pEmpty in place of rows when there
// are none (or only ".."). A row: the name in its ink (cut before the kind's column, 59 % across), the kind (small, dim),
// a note (small, in its ink, 68 % across: "2 SAVES"), pRight at the right end (a size); each may be 0
struct TRMLookRow
{
	const char	*pName;
	uint32_t	nInk;
	const char	*pKind;
	const char	*pNote;
	uint32_t	nNoteInk;
	const char	*pRight;
	uint32_t	nKindInk;	// 0: dim (a game's 50 Hz release: amber)
};
int RMLookListRows (const TRMLook &L, int yTop);		// the rows that fit under yTop
void RMLookListBody (const TRMLook &L, int y, const char *pWhere, const TRMLookRow *pRows, int nRows, int nSel, int *pTop,
		     const char *pEmpty);

// Settings' rows from y: the label, the value at 30 % across (shown "< value >" when left and right change it, cyan),
// the note at the right end where it fits; a gap above a row that starts a group; the selection cyan
struct TRMLookSetting
{
	const char	*pLabel, *pValue, *pNote;
	bool		bChange;
	bool		bGap;
};
void RMLookSettingsBody (const TRMLook &L, int y, const TRMLookSetting *pRows, int nRows, int nSel);

// A menu panel over the paused game, centred: the app's name and pSecond (the game) in the title band, the rows (a value
// shown "< value >" at the right), the note under them (amber: a question, a confirmation), the keys' pairs. pRect gets
// the panel's x, y, width and height in L.S (its border included)
struct TRMLookMenuRow { const char *pLabel, *pValue; };	// pValue 0: an action
void RMLookMenu (const TRMLook &L, const char *pSecond, const TRMLookMenuRow *pRows, int nRows, int nSel, const char *pNote,
		 const char *const *pKeys, int *pRect = 0);

// A paragraph wrapped at words into width w, each line centred; returns the y under it
int RMLookParagraph (const TRMLook &L, int y, int w, const char *pText, const TRMFont &rFont, uint32_t nInk);

#endif
