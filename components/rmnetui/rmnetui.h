// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmnetui: the NETWORK section, one for the launcher, the emulators and MetalNext (the launcher's page,
// moved here unchanged). Portable (the PC's drafts draw it): the caller fills the model (the connection, the
// clock, the file server; Wi-Fi's state and JOIN's and FORGET's lists where the app has them) and draws the body under
// its own header, in rmlook's colours.
//
// The main view: CONNECTION (via, the link, the address, gateway, DNS), WI-FI (its state, the networks saved: the
// launcher's and MetalNext's; the emulators' NETWORK has none), CLOCK (the time three times the size, the date, the zone,
// the last sync), FILE SERVER (off or its address), and under them ACTION (the model's actions, one chosen, a line of
// help). Over it: ZONE's list, JOIN's networks in range, FORGET's networks saved, a typed name or password; or, the
// file server on, its own screen (the address in big letters, the transfers).
#ifndef RM_RMNETUI_H
#define RM_RMNETUI_H

#include "rmlook.h"

enum TRMNetView
{
	RMNetMain,
	RMNetZone,			// the zones' list
	RMNetFiles,			// the file server running
	RMNetJoin,			// the networks in range
	RMNetText,			// typing a network's name or password
	RMNetForget			// the networks saved, to forget one
};

struct TRMNetWiFi			// a network in JOIN's or FORGET's list
{
	const char	*pName;
	int		nRSSI;		// dBm; 0: not shown (FORGET)
	bool		bSecured;
};

struct TRMNetModel
{
	const char		*pVia = 0;		// "cable", "Wi-Fi"
	const char		*pEthernet = 0;		// the link: "connected, 1000BASE-T" or "joining Home"
	const char		*pAddress = 0;		// "10.42.0.113 (DHCP)"
	const char		*pGateway = 0;
	const char		*pDns = 0;
	bool			bWiFiGroup = true;	// the WI-FI group (the launcher, MetalNext); not in the emulators'
	const char		*pWifi = 0;		// Wi-Fi's state
	const char		*pKnown = 0;		// the networks saved, "Home, Office", or 0
	const char *const	*pActions = 0;		// the actions' names (0: SYNC CLOCK, ZONE, FILE SERVER)
	int			nActions = 3;
	const char *const	*pHelps = 0;		// a line on each action
	// JOIN and FORGET
	const TRMNetWiFi	*pList = 0;
	int			nList = 0;
	int			nListSelected = 0;
	bool			bScanning = false;
	bool			bOther = false;		// JOIN: "Other network" as the last row
	// typing
	const char		*pFieldTitle = 0;	// "PASSWORD FOR Home"
	const char		*pField = 0;		// the text typed
	bool			bHidden = false;	// shown as stars
	const char		*pTime = 0;		// "22:58:31", or 0 until the clock is known
	const char		*pDate = 0;		// "Monday 23 November 2026"
	const char		*pZone = 0;		// "Madrid: CET, UTC+1 (summer CEST, UTC+2)"
	const char		*pSynced = 0;		// "3 min ago, pool.ntp.org"
	const char		*pFiles = 0;		// "off"
	int			nAction = 0;		// the action chosen
	TRMNetView		View = RMNetMain;
	const char *const	*pZones = 0;		// the zones' list
	int			nZones = 0;
	int			nZoneSelected = 0;
	const char		*pZoneCurrent = 0;	// the zone in use, marked * in the list
	const char		*pUrl = 0;		// FILE SERVER: "http://10.42.0.113/"
	const char		*pPin = 0;		// FILE SERVER: its PIN when one is asked (optional), or 0
	const char		*pQrText = 0;		// FILE SERVER: what its QR code holds (the address, with the PIN), or 0
	const char		*pFilesNow = 0;		// FILE SERVER: the transfer under way, or 0
	const char *const	*pFilesRecent = 0;	// FILE SERVER: the last jobs, newest first
	int			nFilesRecent = 0;
	const char		*pFilesCounts = 0;	// FILE SERVER: "3 written, 12 read, 1 deleted"
	bool			bShown = false;		// the screen showing NETWORK says so (the caller's loop: the clock, typing)
};

// Where the body goes and in what: the surface (the frame, or composite's safe area), one font, the pads, a line's
// height and its text's inset, the body's first and last rows (under the header, above the footer)
struct TRMNetLayout
{
	TRMSurface	S;
	const TRMFont	*pFont;
	int		nPadX, nPadY;
	int		nRow, nRowPad;
	int		nTop, nBottom;
};

// The layout under an rmlook screen's header and over its footer, in its text font, with the launcher's spacing (the
// same page in every app)
TRMNetLayout RMNetLayout (const TRMLook &L);

// The body for M.View
void RMNetDraw (const TRMNetLayout &L, const TRMNetModel &M);

// The footer's keys for M.View, as rmlook's pairs (bLaunched: Esc goes to the launcher from the main view)
const char *const *RMNetFooter (const TRMNetModel &M, bool bLaunched);

#endif
