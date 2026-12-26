// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// NextZXOS downloaded from SpecNext: SpecNext's sn-lite zip, pinned
// by its address, size and SHA-256 (jnext's way), fetched over HTTPS into the card, checked, unpacked (each file's
// CRC-32) into NX_GET_FOLDER, the zip deleted; then the card image maker takes the folder as any other System/Next's
// files. The Pi's nxget.cpp registers it (NxUISetGetter); without it (the PC's drafts) the screens don't offer it.
// A new SpecNext distribution: a MetalNext release with the new pin.
#ifndef METALNEXT_NXGET_H
#define METALNEXT_NXGET_H

#include <string>

#define NX_GET_HOST	"downloads.specnext.com"
#define NX_GET_URL	"https://" NX_GET_HOST "/distro/26.11a/sn-lite-26.11a.zip"
#define NX_GET_ZIP	"sn-lite-26.11a.zip"
#define NX_GET_SIZE	57057004ull
#define NX_GET_SHA256	"807a0fc1fc4facf2c507aa6f67ab11a6865641ad0d9694c989c6e6298f28c605"
#define NX_GET_FILES	774				// what it unpacks to: its files and their bytes
#define NX_GET_UNPACKED	102652418ull
#define NX_GET_FOLDER	"METALNEXT/sn-lite-26.11a"	// beside it while it is made: ".part" (the zip, the folder)

struct TNxGetter
{
	// Downloaded and unpacked into NX_GET_FOLDER: true; else false with why ("cancelled" for Esc, a pad's B)
	bool (*Get) (std::string &rWhy);
	// The network up (cable or Wi-Fi), for the question's line
	bool (*Online) (void);
	// METALNEXT made if the card has none (a new card), before NEXTZXOS opens there
	void (*Prepare) (void);
};

void NxUISetGetter (const TNxGetter &rGetter);

#endif
