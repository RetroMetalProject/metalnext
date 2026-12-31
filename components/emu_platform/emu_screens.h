// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// emu_platform's picture and screens, drawn with rmui: portable, so the kernel and the PC
// drafts draw the same. The look is the launcher's: deep blue bands, the current item black
// on amber, Terminus Bold 20 x 10.
#ifndef RM_EMU_SCREENS_H
#define RM_EMU_SCREENS_H

#include <stdint.h>

#include "rmui.h"

enum TEmuScale
{
	EmuScale43,		// one picture (tv_width): the TV's width, 960 across, each row 3 times: 256 pixels 3.75 wide, 320 pixels 3
	// composite, into the 720 x 480 (576) frame, each row in both rows of its pair:
	EmuScaleTV,			// NATIVE: the TV's width, 640 samples (47.4 us): 256 pixels 2.5, 320 2
					// (RaspMetal: with a pixel shape, 2.5 samples for an 8:7 pixel)
	EmuScaleTVSharp,		// SHARP: 2 samples a pixel, integer both ways (256: a fifth narrower)
	// RaspMetal: VIDEO SCALING on HDMI, in the picture's shape (TEmuGame's nAspectNum / nAspectDen)
	EmuScaleInteger,		// INTEGER: the largest whole multiple that shows every row (240: 3 at 720p, 4 at 1080p),
					// across the whole one nearest to the shape (8:7: 3 and 5)
	EmuScaleFiltered,		// AREA (once FILTERED): every row filling the height, area-weighted both ways
	// RaspMetal: the game drawn twice into a frame of its own size (16:9), which the
	// GPU scales to the display with config.txt's scaling_kernel (the app's video.txt: 0, the firmware's)
	EmuScaleHW2,			// HW 2X: 910 x 512, the GPU 1.40625 to 720p, 2.109 to 1080p
	// RaspMetal (zepto8): a small picture (PICO-8's 128 x 128) on composite, two TV lines a row
	EmuScaleTV2,			// 2X: NATIVE's width twice over (a square pixel: 4.375 samples, 128 pixels 560
					// across), each row in four frame rows; the middle rows that fit (480: 120, 576: 128)
	EmuScaleFit,			// FIT: every row in the TV's lines (240, 288), square, area-weighted both ways
					// (128 x 128 at 60 Hz: 525 x 240, each line both rows of its pair)
	EmuScaleFull43,			// RaspMetal: a picture of any size (picture_size), always 4:3: HDMI, the
					// frame's height, area-weighted both ways, as the HVS's
	EmuScaleTVFull,			// the same on composite: 640 samples across, each row a TV line, centred; more rows than
					// lines fitted (progressive: 480 rows two a line)
	EmuScaleTVFullI			// and interlaced: over 288 rows, each a row of the frame
};
// Where a pixel isn't a whole number of output pixels wide (3.75, 2.5), it is area-weighted: an
// output pixel takes the source pixels it covers by their share, so every pixel is as wide and an edge
// softens by one output pixel at most.

struct TEmuGame
{
	const uint8_t	*pPixels;	// row 0, pixel 0
	int		nPitch;		// bytes a row
	int		nWidth;		// 256 (up to 352; 320 for the Mega Drive's H40)
	int		nHeight;	// 240 (RaspMetal: up to 256; the middle rows that fit are shown)
	const uint32_t	*pLut;		// 256 colours, 0xFFRRGGBB (bytes a pixel)
	bool		bRGB;		// pixels are 32-bit, 0xFFRRGGBB, not bytes (pLut unused)
	int		nShapeNum;	// RaspMetal: a pixel nShapeNum / nShapeDen as wide as tall on a
	int		nShapeDen;	// TV (the PC Engine's 8 / 7, 6 / 7), or 0: none
	bool		bHalfPixels;	// RaspMetal: nWidth counts half pixels (the Next's 640 for its 320): the
					// picture's size that of nWidth / 2 pixels, every source pixel read
	int		nAspectNum = 0;	// RaspMetal: ASPECT RATIO on HDMI: a pixel nAspectNum / nAspectDen as wide as
	int		nAspectDen = 0;	// tall in INTEGER and AREA, or 0: square
};

// The game's picture, centred; bBars: the sides black too (after a screen covered them). On composite,
// the whole frame (not the safe area). RaspMetal: returns the picture's width as drawn. bDim (RaspMetal):
// each row at 90/256 of its brightness on its way out (behind a machine's own menu: the frame is Device memory,
// and darkening it there by reading it back cost 379 ms a redraw at 1080p on the 3B+)
int EmuDrawGame (const TRMSurface &rSurface, const TEmuGame &rGame, TEmuScale Scale, bool bBars, bool bDim = false);
// RaspMetal: a 32-bit game's frame copied as it is into the surface's top left, a source pixel a pixel (half
// pixels each one: the 720 of the Next's 360), for the GPU's scaler to scale (the Pi 3's INTEGER)
// bytes by their colours too; nTimes 2: each pixel twice both ways (HW 2X)
void EmuCopyGame (const TRMSurface &rSurface, const TEmuGame &rGame, int nTimes = 1);
// RaspMetal: ASPECT RATIO: the console's pixel shape (none: square), the picture stretched to 4:3, square pixels
enum TEmuAspect { EmuAspectTV, EmuAspect43, EmuAspectSquare, EmuAspects };
void EmuSetAspect (TEmuGame *pGame, TEmuAspect Aspect);
// RaspMetal: where VIDEO SCALING puts the game's picture on a display of nWidth x nHeight: INTEGER's whole multiples,
// else the whole height; the one place both the CPU's drawing and the HVS's take it from. The left edge on 4 pixels
struct TEmuPlace { int nX, nY, nWidth, nHeight; };
TEmuPlace EmuPlace (const TEmuGame &rGame, TEmuScale Scale, int nWidth, int nHeight);
// RaspMetal: a TV scale's picture width in samples (NATIVE, SHARP, 2X), as EmuDrawGame draws it. The PIXELS row
// shows only where NATIVE and SHARP differ (MetalNext's 320 pixels are 640 samples either way)
int EmuTVWidth (const TEmuGame &rGame, TEmuScale Scale);

struct TEmuPickerEntry
{
	const char	*pName;		// the file's name without its extension
	unsigned	nBytes;
	bool		bSave;		// <name>.sav beside it
	unsigned	nStates;	// <name>.st1 ... .stZ beside it
	// RaspMetal: the game's release, from the machine (the Mega Drive's cartridge header), or 0
	const char	*pTag;		// a short column ("USA", "J U E", "50 HZ"), up to 5 characters
	bool		bTagMarked;	// in yellow (a 50 Hz game)
	const char	*pTagInfo;	// on the line under the list for the selected game ("Header: J U E, runs as USA")
};

struct TEmuPickerModel
{
	const char		*pTitle;	// "MASTER SYSTEM"
	const char		*pDir;		// "SMS"
	const TEmuPickerEntry	*pEntries;
	int			nEntries;
	int			nSelected;
	int			nTop;		// adjusted to keep the selection on screen
	const char		*pPlaying;	// the game loaded, or 0
	const char		*pBoard;	// "Pi 3 Model B+"
	const char		*pBuild;	// "sms 1a2b3c4"
	const char		*pMessage;	// in the footer instead of the keys, or 0
	bool			bTags;		// RaspMetal: some entry has a pTag: the tag column
};

void EmuDrawPicker (const TRMSurface &rSurface, const TRMFont &rFont, TEmuPickerModel &rModel);
int EmuPickerRows (const TRMSurface &rSurface, const TRMFont &rFont);

struct TEmuMenuRow
{
	const char	*pLabel;	// "SAVE STATE"
	const char	*pValue;	// "1", "X3"... shown as < value >; 0: an action
};

struct TEmuMenuModel
{
	const char		*pGame;		// the game's name
	const TEmuMenuRow	*pRows;
	int			nRows;
	int			nSelected;
	const char		*pNote;		// a line under the rows (what the last action did), or 0
};

// The menu: a panel over whatever is on the surface (the paused game); pRect, if given, gets the panel's
// x, y, width and height (composite presents only that)
void EmuDrawMenu (const TRMSurface &rSurface, const TRMFont &rFont, const TEmuMenuModel &rModel,
		  int *pRect = 0);

// RaspMetal: a long piece of work during a load (MetalNext making its base): the title
// band, a heading in big letters, a line, a progress bar, the step and a line under it, a footer band
struct TEmuProgressModel
{
	const char	*pTitle;	// "ZX SPECTRUM NEXT", black on yellow
	const char	*pRight;	// beside it: "METALNEXT/  Pi 3 Model B+"
	const char	*pHeading;	// "PREPARING NEXTZXOS"
	const char	*pLine;		// what it is for, how long
	int		nPercent;	// the bar, 0-100; below 0, none (a notice: the display on HDMI1)
	const char	*pStep;		// "THE COMMAND LINE", in yellow
	const char	*pDetail;	// "step 4 of 5: ..."
	const char	*pFooter;	// left in the footer band
	const char	*pBuild;	// right in the footer band
};

void EmuDrawProgress (const TRMSurface &rSurface, const TRMFont &rFont, const TEmuProgressModel &rModel);

// RaspMetal (an OSD toggled with F11; every machine, one level, top right, one column, opaque):
// label and value lines in a narrow dark box at the surface's top right, a character's height from the top and two characters'
// width from the right (the caller gives composite's safe area); pRect as the menu's
struct TEmuOsdLine
{
	const char	*pLabel;	// "MACHINE"
	const char	*pValue;	// "60 Hz, 6 in 5"
};

struct TEmuOsdModel
{
	const TEmuOsdLine	*pLines;
	int			nLines;
};

// bFlush: right in the corner, no frame, no margin: for the frames of the game's size
void EmuDrawOsd (const TRMSurface &rSurface, const TRMFont &rFont, const TEmuOsdModel &rModel, int *pRect = 0, bool bFlush = false);
// RaspMetal: a toast in the OSD's look at the surface's bottom right (two character widths from the
// right edge, a character's height from the bottom): the title in grey above, the value in white ("CROP", "240P")
void EmuDrawToast (const TRMSurface &rSurface, const TRMFont &rFont, const char *pTitle, const char *pValue, int *pRect = 0,
		   bool bFlush = false);

// RaspMetal: a w x h block of pixels (pSrc, nSrcPitch pixels a row) into a surface at x, y, 16 bytes a store from each row's
// first 16-byte boundary (the frame is Device memory: memcpy's small stores cost the OSD 2.2 ms a frame on the 4B)
void EmuPutBox (const TRMSurface &rDst, int x, int y, const uint32_t *pSrc, int nSrcPitch, int w, int h);

#endif
