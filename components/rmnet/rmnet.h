// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmnet: the network for every app: Ethernet or Wi-Fi, in place of an app's own
// CNetSubSystem. Boards with an Ethernet port (3B, 3B+, 4B, 5) use the cable, the others Wi-Fi; `net
// wifi` or `net ethernet` in the card's settings.txt overrides it. Wi-Fi is Circle's addon/wlan (the
// chip's firmware from the card's /firmware/) and its WPA supplicant, which reads the networks from
// wpa_supplicant.conf in the card's root when it starts; it starts only if a network is saved there.
//
// The launcher's JOIN: Scan lists the networks in range (only while the supplicant doesn't run: it
// reads the scan results itself), Save writes a network with the key derived from its password
// (PBKDF2, as wpa_supplicant does; never the password), Forget removes one. A restart joins.
//
// Initialize after rmfiles mounted the card. Scan's start and Save/Forget use the card or the chip:
// call them from the main loop.
#ifndef RM_RMNET_H
#define RM_RMNET_H

#include <circle/net/netconfig.h>
#include <circle/net/netsubsystem.h>
#include <circle/types.h>

#define RMNET_SSID_MAX		32
#define RMNET_KNOWN_MAX		8
#define RMNET_CONFIG		"SD:/wpa_supplicant.conf"
#define RMNET_FIRMWARE		"SD:/firmware/"
#define RMNET_COUNTRY		"ES"
#define RMNET_HOSTNAME		"raspmetal"

struct TRMWiFiNetwork
{
	char		SSID[RMNET_SSID_MAX + 1];
	int		nRSSI;		// dBm
	boolean		bSecured;
	unsigned	nChannel;
};

class CBcm4343Device;
class CWPASupplicant;

class CRMNet
{
public:
	CRMNet (void);
	~CRMNet (void);

	static CRMNet *Get (void)		{ return s_pThis; }

	boolean Initialize (void);		// FALSE: no network on this board

	CNetSubSystem *GetNet (void)		{ return m_pNet; }
	boolean IsRunning (void) const		{ return m_pNet != 0 && m_pNet->IsRunning (); }
	CNetConfig *GetConfig (void)		{ return m_pNet->GetConfig (); }

	boolean IsWiFi (void) const		{ return m_bWiFi; }
	boolean IsJoining (void) const		{ return m_pSupplicant != 0; }	// the supplicant runs
	boolean IsWiFiConnected (void) const;
	static boolean BoardHasEthernet (void);
	static boolean BoardHasWiFi (void);
	static boolean ParseIP (const char *pText, u8 *pIP);	// "192.168.15.250"

	// JOIN's list: StartScan (it may start the chip first: a second or two), then PollScan every frame
	// until *pDone; the networks in range, strongest first, each name once. FALSE: can't scan now
	boolean StartScan (void);
	unsigned PollScan (TRMWiFiNetwork *pList, unsigned nMax, boolean *pDone);

	// For `wifi` on the link: the last scan's messages, networks seen, and those left out (and why)
	void GetScanStats (unsigned *pMessages, unsigned *pBSS, unsigned *pShort, unsigned *pVersion,
			   unsigned *pHidden) const;
	boolean IsChipStarted (void) const	{ return m_pWLAN != 0; }
	boolean Control (const char *pCommand);	// a driver command (`wifictl`), the chip started first

	// wpa_supplicant.conf
	static unsigned GetKnown (char Names[][RMNET_SSID_MAX + 1], unsigned nMax);
	static boolean Save (const char *pSSID, const char *pPassword);	// "" for an open network
	static boolean Forget (const char *pSSID);
	static boolean ApplyBand (void);	// the saved networks rewritten for `wifi_band` (2.4 or any)

private:
	boolean StartChip (void);

	CBcm4343Device		*m_pWLAN;
	CNetSubSystem		*m_pNet;
	CWPASupplicant		*m_pSupplicant;
	boolean			m_bWiFi;

	// the scan under way
	u64			m_nScanUntil;
	TRMWiFiNetwork		m_Found[32];
	unsigned		m_nFound;
	unsigned		m_nMessages, m_nBSS, m_nShort, m_nVersion, m_nHidden;

	static CRMNet		*s_pThis;
};

#endif
