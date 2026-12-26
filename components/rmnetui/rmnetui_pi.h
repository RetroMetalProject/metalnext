// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmnetui_pi: the NETWORK section's Pi side, moved from the launcher's kernel unchanged: the model filled from
// rmnet (the cable or Wi-Fi), rmclock and the file server; the section's keys carried out (SYNC CLOCK, ZONE, FILE
// SERVER, JOIN with its scan and fields, FORGET, USE WI-FI or USE CABLE); a typed name or password. One for the launcher,
// the emulators and MetalNext; bFull: the WI-FI group, JOIN, FORGET and USE (the launcher's and MetalNext's), else the
// emulators' three actions.
//
// From the caller's main loop: Fill before drawing NETWORK (every second while it shows), Key and Char with its input,
// Poll every frame (JOIN's scan, a chip's start after its message is on the screen). What it says comes back through
// TakeMessage; a network setting changed asks a restart (RestartRequested).
#ifndef RM_RMNETUI_PI_H
#define RM_RMNETUI_PI_H

#include <circle/string.h>
#include <circle/types.h>
#include "rmnet.h"
#include "rmnetui.h"
#include "rmfileserver.h"

#define RMNETUI_SCAN_MAX	24

class CRMNetHost
{
public:
	CRMNetHost (CRMNet *pNet, TRMNetModel *pModel, bool bFull);
	~CRMNetHost (void);

	void Fill (void);			// the model from the network, the clock and the file server
	void Key (unsigned nKey);		// a key (rminput's) in the section
	void Char (char ch);			// a typed character: the field's, while one is open
	void Poll (void);			// every frame: JOIN's scan; a chip started once its message was drawn
	void LoadKnown (void);			// the networks saved (wpa_supplicant.conf): at boot, after a change

	boolean IsTyping (void) const		{ return m_pModel->View == RMNetText; }
	boolean TakeDirty (void);		// something to redraw
	boolean TakeMessage (const char **ppMessage);	// a new message (or 0 to clear) for the caller's screen
	boolean RestartRequested (void) const	{ return m_bRestart; }

	boolean IsFilesOn (void) const		{ return g_Files.bOpen; }
	void FilesOff (void);			// File Commander opens, or the section is left: answers "off"

	// the link's `wifi`
	unsigned GetKnownCount (void) const	{ return m_nKnown; }
	boolean IsScanning (void) const		{ return m_bScanning; }
	unsigned GetScanCount (void) const	{ return m_nScan; }

private:
	void Say (const char *pText);
	void ShowScan (void);
	void StartJoin (void);
	void StartScan (void);
	void TypeField (int nStep, const char *pTitle);	// 0 a network's name, 1 its password
	void EndField (void);
	void SaveNetwork (const char *pPassword);

	CRMNet			*m_pNet;
	TRMNetModel		*m_pModel;
	bool			m_bFull;

	CString			m_Ethernet, m_Address, m_Gateway, m_Dns, m_Time, m_Date, m_Synced;
	CFilesServer		*m_pFilesServer;
	CString			m_Url, m_FilesState, m_FilesCounts, m_QrText;
	const char		*m_FilesRecent[FILES_RECENT];
	CString			m_Via, m_Wifi, m_KnownText, m_FieldTitle, m_FieldTitleText;
	const char		*m_ActionNames[6], *m_ActionHelps[6];
	char			m_Known[RMNET_KNOWN_MAX][RMNET_SSID_MAX + 1];
	unsigned		m_nKnown;
	TRMWiFiNetwork		m_Scan[RMNETUI_SCAN_MAX];
	unsigned		m_nScan;
	boolean			m_bScanning;
	unsigned		m_nScanStart;	// JOIN's chip to start after this many polls (its message drawn first)
	TRMNetWiFi		m_List[RMNETUI_SCAN_MAX];
	char			m_Text[64];	// the field typed; wiped when done
	unsigned		m_nText;
	int			m_nTextStep;
	boolean			m_bHidden;
	char			m_JoinSSID[RMNET_SSID_MAX + 1];
	boolean			m_bConfirm;	// FORGET asked its question
	boolean			m_bRestart;	// a network setting changed: restart

	boolean			m_bDirty;
	boolean			m_bSaid;
	CString			m_Message;
	const char		*m_pMessage;
};

#endif
