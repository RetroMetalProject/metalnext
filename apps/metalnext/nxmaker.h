// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext's card image maker as the screens see it (nxui.cpp; the maker: nxmake.cpp), apart from nxui.h so the
// maker and its PC test need none of the screens' headers.
#ifndef METALNEXT_NXMAKER_H
#define METALNEXT_NXMAKER_H

#include <stdio.h>
#include <string>

// The card image maker (nxmake.cpp, on the Pi through nxmake_pi.cpp): whether a folder holds System/Next's files
// (TBBLUE.FW and machines/next/), its files and bytes, the card's free bytes, and the image made from it (to:
// METALNEXT/nextzxos.img), false with why. The size in steps of 512 MB, 4 GB the
// last: 4 GB less 512 KB, the most a file on the card's FAT32 holds (4 GB less a byte) in the Next's card's units
// (its CSD counts 512 KB). Resize: an image copied into a new one of another size, verified, the original kept
// beside it as <name>-old.img until Remove. Unset (the PC's drafts but for the questions): no maker
#define NX_IMAGE_STEP		(512ull << 20)
#define NX_IMAGE_MAX		((4ull << 30) - (512u << 10))
#define NX_IMAGE_DEFAULT	(1ull << 30)

// A size as the screens show it: "512 MB", "1.5 GB", "4 GB" (NX_IMAGE_MAX's 4 GB less 512 KB too)
inline std::string NxSize (unsigned long long nBytes)
{
	char s[24];
	const unsigned long long nTenths = (nBytes * 10 + (1ull << 29)) >> 30;
	if (nBytes < (1ull << 30)) snprintf (s, sizeof s, "%llu MB", (nBytes + (1ull << 19)) >> 20);
	else if (nTenths % 10 != 0) snprintf (s, sizeof s, "%llu.%llu GB", nTenths / 10, nTenths % 10);
	else snprintf (s, sizeof s, "%llu GB", nTenths / 10);
	return s;
}

enum TNxResize { NxResizeFailed, NxResizeCancelled, NxResizeVerified, NxResizeUnverified };

struct TNxMaker
{
	bool (*SystemFiles) (const std::string &rDir);
	bool (*Count) (const std::string &rDir, unsigned &rFiles, unsigned long long &rBytes);
	unsigned long long (*Free) (void);
	// cancelled (Esc, a pad's B): false, why "cancelled"
	bool (*Make) (const std::string &rFrom, const std::string &rTo, unsigned long long nBytes, std::string &rWhy);
	// an image's size, its files and bytes, and the bytes a new image needs for them; false if it has no FAT volume
	bool (*Image) (const std::string &rPath, unsigned long long &rSize, unsigned &rFiles, unsigned long long &rBytes,
		       unsigned long long &rNeeds);
	// rPath copied into a new image of nBytes, verified (Esc skips that), then put in its place, the original renamed
	// to rOld; failed or cancelled: the original as it was
	TNxResize (*Resize) (const std::string &rPath, unsigned long long nBytes, std::string &rOld, std::string &rWhy);
	bool (*Remove) (const std::string &rPath);
};

void NxUISetMaker (const TNxMaker &rMaker);

#endif
