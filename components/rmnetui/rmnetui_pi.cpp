// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmnetui_pi: NETWORK's Pi side, the launcher's kernel's code moved here unchanged (FillNetwork, KeyNetwork,
// JOIN's scan and fields, FORGET, the file server's start): see rmnetui_pi.h.
#include "rmnetui_pi.h"

#include <circle/netdevice.h>
#include <circle/timer.h>
#include <string.h>
#include "rmclock.h"
#include "rmkeys.h"
#include "rmsettings.h"

CRMNetHost::CRMNetHost (CRMNet *pNet, TRMNetModel *pModel, bool bFull)
:	m_pNet (pNet),
	m_pModel (pModel),
	m_bFull (bFull),
	m_pFilesServer (0),
	m_nKnown (0),
	m_nScan (0),
	m_bScanning (FALSE),
	m_nScanStart (0),
	m_nText (0),
	m_nTextStep (0),
	m_bHidden (FALSE),
	m_bConfirm (FALSE),
	m_bRestart (FALSE),
	m_bDirty (FALSE),
	m_bSaid (FALSE),
	m_pMessage (0)
{
	memset (m_Text, 0, sizeof m_Text);
	memset (m_JoinSSID, 0, sizeof m_JoinSSID);
	static const char *s_ZoneLabels[16];
	int nZones = 0;
	for (unsigned i = 0; i < g_nRMZones && i < sizeof s_ZoneLabels / sizeof s_ZoneLabels[0]; i++)
	{
		s_ZoneLabels[i] = g_RMZones[i].pLabel;
		nZones = (int) i + 1;
	}
	m_pModel->pZones = s_ZoneLabels;
	m_pModel->nZones = nZones;
}

CRMNetHost::~CRMNetHost (void)
{
	m_pFilesServer = 0;			// Circle's HTTP server has no stop: left listening (answers "off")
}

void CRMNetHost::Say (const char *pText)
{
	if (pText != 0)
	{
		m_Message = pText;
		m_pMessage = m_Message;
	}
	else
	{
		m_pMessage = 0;
	}
	m_bSaid = TRUE;
	m_bDirty = TRUE;
}

boolean CRMNetHost::TakeMessage (const char **ppMessage)
{
	if (!m_bSaid)
	{
		return FALSE;
	}
	m_bSaid = FALSE;
	*ppMessage = m_pMessage;
	return TRUE;
}

boolean CRMNetHost::TakeDirty (void)
{
	const boolean b = m_bDirty;
	m_bDirty = FALSE;
	return b;
}

void CRMNetHost::FilesOff (void)
{
	if (g_Files.bOpen)
	{
		g_Files.bOpen = FALSE;		// the server answers "off" from now on
		if (m_pModel->View == RMNetFiles)
		{
			m_pModel->View = RMNetMain;
		}
		m_bDirty = TRUE;
	}
}

// JOIN's chip started once its message was drawn; the scan's results (redrawn only when the list changes: the Wi-Fi
// driver's tasks need the frame's spare time)
void CRMNetHost::Poll (void)
{
	if (m_nScanStart != 0 && --m_nScanStart == 0)
	{
		StartScan ();
	}
	if (m_bScanning)
	{
		boolean bDone;
		const unsigned nBefore = m_nScan;
		m_nScan = m_pNet->PollScan (m_Scan, RMNETUI_SCAN_MAX, &bDone);
		m_bScanning = !bDone;
		if (m_nScan != nBefore || bDone)
		{
			ShowScan ();
			m_bDirty = TRUE;
		}
	}
}

void CRMNetHost::Fill (void)
{
	const boolean bBoth = CRMNet::BoardHasEthernet () && CRMNet::BoardHasWiFi ();
	if (m_pNet->IsWiFi ())
	{
		m_Via = "Wi-Fi";
	}
	else
	{
		m_Via = "cable";
	}
	CNetDevice *pEthernet = CNetDevice::GetNetDevice (NetDeviceTypeEthernet);
	if (m_pNet->IsWiFi ())
	{
		m_Ethernet = m_pNet->IsWiFiConnected () ? "connected" : m_pNet->IsJoining () ? "joining..." : "no network saved";
	}
	else if (pEthernet == 0)
	{
		m_Ethernet = "no Ethernet";
	}
	else if (!pEthernet->IsLinkUp ())
	{
		m_Ethernet = "no cable";
	}
	else
	{
		m_Ethernet.Format ("connected, %s", CNetDevice::GetSpeedString (pEthernet->GetLinkSpeed ()));
	}

	CNetConfig *pConfig = m_pNet->IsRunning () ? m_pNet->GetConfig () : 0;	// no network (none on the board): none
	if (m_pNet->IsRunning ())
	{
		CString IP;
		pConfig->GetIPAddress ()->Format (&IP);
		m_Address.Format ("%s%s", (const char *) IP, pConfig->IsDHCPUsed () ? " (DHCP)" : "");
		pConfig->GetDefaultGateway ()->Format (&m_Gateway);
		pConfig->GetDNSServer ()->Format (&m_Dns);
	}
	else
	{
		m_Address.Format ("waiting... %u s", CTimer::Get ()->GetUptime ());
		m_Gateway = "-";
		m_Dns = "-";
	}
	m_pModel->pEthernet = m_Ethernet;
	m_pModel->pAddress = m_Address;
	m_pModel->pGateway = m_Gateway;
	m_pModel->pDns = m_Dns;
	m_pModel->pVia = m_Via;
	if (!CRMNet::BoardHasWiFi ())		m_Wifi = "none on this board";
	else if (!m_pNet->IsWiFi ())		m_Wifi = "off (on the cable)";
	else if (m_pNet->IsWiFiConnected ())	m_Wifi = "connected";
	else if (m_pNet->IsJoining ())		m_Wifi = "joining...";
	else					m_Wifi = "no network: use JOIN";
	m_pModel->pWifi = m_Wifi;
	m_KnownText = "";
	for (unsigned i = 0; i < m_nKnown; i++)
	{
		if (i > 0) m_KnownText.Append (", ");
		m_KnownText.Append (m_Known[i]);
	}
	m_pModel->pKnown = m_nKnown != 0 ? (const char *) m_KnownText : 0;

	// the actions: USE WI-FI or USE CABLE only where the board has both; the emulators' three
	m_pModel->bWiFiGroup = m_bFull;
	if (!m_bFull)
	{
		static const char *const Names[] = {"SYNC CLOCK", "ZONE", "FILE SERVER"};
		static const char *const Helps[] =
		{
			"Set the clock from the internet now.",
			"Choose your time zone.",
			"Copy games to the card from a browser.",
		};
		for (unsigned i = 0; i < 3; i++)
		{
			m_ActionNames[i] = Names[i];
			m_ActionHelps[i] = Helps[i];
		}
		m_pModel->nActions = 3;
	}
	else
	{
		static const char *const Names[] = {"SYNC CLOCK", "ZONE", "FILE SERVER", "JOIN", "FORGET", 0};	// once FILES
		static const char *const Helps[] =
		{
			"Set the clock from the internet now.",
			"Choose your time zone.",
			"Manage the card from a browser.",
			"Connect to a Wi-Fi network.",
			"Remove a saved network.",
			0,
		};
		for (unsigned i = 0; i < 5; i++)
		{
			m_ActionNames[i] = Names[i];
			m_ActionHelps[i] = Helps[i];
		}
		m_pModel->nActions = 5;
		if (bBoth)
		{
			m_ActionNames[5] = m_pNet->IsWiFi () ? "USE CABLE" : "USE WI-FI";
			m_ActionHelps[5] = m_pNet->IsWiFi () ? "Use the cable instead (restarts)."
							     : "Use Wi-Fi instead (restarts).";
			m_pModel->nActions = 6;
		}
	}
	m_pModel->pActions = m_ActionNames;
	m_pModel->pHelps = m_ActionHelps;
	if (m_pModel->nAction >= m_pModel->nActions)
	{
		m_pModel->nAction = 0;
	}

	// JOIN and FORGET's lists, the field
	m_pModel->pList = m_List;
	m_pModel->bScanning = m_bScanning;
	m_pModel->pFieldTitle = m_FieldTitle;
	m_pModel->pField = m_Text;
	m_pModel->bHidden = m_bHidden;

	CRMClock *pClock = CRMClock::Get ();
	m_pModel->pTime = 0;
	m_pModel->pDate = 0;
	m_pModel->pZone = pClock != 0 ? pClock->GetZone ()->pLabel : g_RMZones[0].pLabel;
	for (unsigned i = 0; pClock == 0 && i < g_nRMZones; i++)
	{
		if (strcmp (g_RMZones[i].pKey, CRMSettings::Get ()->GetString ("zone", "madrid")) == 0)
		{
			m_pModel->pZone = g_RMZones[i].pLabel;	// no network yet: the zone saved
		}
	}
	m_pModel->pZoneCurrent = m_pModel->pZone;
	if (CRMClock::HasTime ())
	{
		const unsigned nTime = CTimer::Get ()->GetLocalTime ();
		const unsigned s = nTime % 86400;
		m_Time.Format ("%02u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
		CRMClock::FormatDate (nTime, &m_Date);
		m_pModel->pTime = m_Time;
		m_pModel->pDate = m_Date;
	}
	if (pClock != 0 && pClock->IsKnown ())
	{
		const unsigned nAgo = pClock->GetSecondsSinceSync ();
		if (nAgo < 60)		m_Synced.Format ("%u s ago, %s", nAgo, pClock->GetServer ());
		else if (nAgo < 7200)	m_Synced.Format ("%u min ago, %s", nAgo / 60, pClock->GetServer ());
		else			m_Synced.Format ("%u h ago, %s", nAgo / 3600, pClock->GetServer ());
		if (pClock->GetError ()[0] != '\0')
		{
			m_Synced.Append ("; the last try: ");
			m_Synced.Append (pClock->GetError ());
		}
	}
	else if (pClock != 0)
	{
		m_Synced.Format ("not yet, %s: %s", pClock->GetServer (),
				 pClock->GetError ()[0] != '\0' ? pClock->GetError () : "asking");
	}
	else
	{
		m_Synced = "not yet";
	}
	m_pModel->pSynced = m_Synced;

	// FILES
	CString IP;
	if (m_pNet->IsRunning ())
	{
		pConfig->GetIPAddress ()->Format (&IP);
	}
	m_Url.Format ("http://%s/", (const char *) IP);
	if (g_Files.bOpen)
	{
		m_FilesState.Format ("on: %s", (const char *) m_Url);
	}
	else
	{
		m_FilesState = "off";
	}
	m_FilesCounts.Format ("%u written, %u read, %u deleted, %u failed", g_Files.nWritten, g_Files.nRead,
			      g_Files.nDeleted, g_Files.nFailed);
	for (unsigned i = 0; i < g_Files.nRecent; i++)
	{
		m_FilesRecent[i] = g_Files.Recent[i];
	}
	m_pModel->pFiles = m_FilesState;
	m_pModel->pUrl = m_Url;
	// the PIN when one is asked; the QR code the address, with the PIN for the page to take (#pin=)
	m_pModel->pPin = g_Files.Pin[0] != '\0' ? g_Files.Pin : 0;
	if (g_Files.Pin[0] != '\0') m_QrText.Format ("%s#pin=%s", (const char *) m_Url, g_Files.Pin);
	else m_QrText = m_Url;
	m_pModel->pQrText = m_QrText;
	m_pModel->pFilesNow = g_Files.Now[0] != '\0' ? g_Files.Now : 0;
	m_pModel->pFilesCounts = m_FilesCounts;
	m_pModel->pFilesRecent = m_FilesRecent;
	m_pModel->nFilesRecent = (int) g_Files.nRecent;
}

void CRMNetHost::LoadKnown (void)
{
	m_nKnown = CRMNet::GetKnown (m_Known, RMNET_KNOWN_MAX);
}

void CRMNetHost::ShowScan (void)
{
	for (unsigned i = 0; i < m_nScan; i++)
	{
		m_List[i] = {m_Scan[i].SSID, m_Scan[i].nRSSI != 0 ? m_Scan[i].nRSSI : -1, m_Scan[i].bSecured != 0};
	}
	m_pModel->nList = (int) m_nScan;
	m_pModel->bOther = true;
}

void CRMNetHost::StartJoin (void)
{
	if (!CRMNet::BoardHasWiFi ())
	{
		Say ("This board has no Wi-Fi.");
		return;
	}
	if (m_pNet->IsJoining ())
	{
		// the supplicant reads the scan results: no list while it runs, a typed name
		TypeField (0, "NETWORK NAME");
		return;
	}
	Say ("Starting the Wi-Fi chip...");
	m_nScanStart = 2;			// two polls: the caller draws the message between them (a second or two to start)
	m_bDirty = TRUE;
}

void CRMNetHost::StartScan (void)
{
	if (!m_pNet->StartScan ())
	{
		Say ("Wi-Fi did not start: is /firmware/ on the card?");
		return;
	}
	m_bScanning = TRUE;
	m_nScan = 0;
	ShowScan ();
	m_pModel->nListSelected = 0;
	m_pModel->View = RMNetJoin;
	m_bDirty = TRUE;
	Say (0);
}

void CRMNetHost::TypeField (int nStep, const char *pTitle)
{
	m_nTextStep = nStep;
	memset (m_Text, 0, sizeof m_Text);
	m_nText = 0;
	m_bHidden = nStep == 1;
	m_FieldTitle = pTitle;
	m_pModel->View = RMNetText;
	m_bDirty = TRUE;
}

void CRMNetHost::EndField (void)
{
	memset (m_Text, 0, sizeof m_Text);	// the password goes no further than the card's key
	m_nText = 0;
	m_pModel->View = RMNetMain;
	m_bDirty = TRUE;
}

void CRMNetHost::Char (char ch)
{
	const unsigned nMax = m_nTextStep == 0 ? RMNET_SSID_MAX : 63;
	if (m_nText < nMax && ch >= ' ')
	{
		m_Text[m_nText++] = ch;
		m_Text[m_nText] = '\0';
		m_bDirty = TRUE;
	}
}

void CRMNetHost::SaveNetwork (const char *pPassword)
{
	if (!CRMNet::Save (m_JoinSSID, pPassword))
	{
		Say ("Password: 8 to 63 characters.");
		return;
	}
	CString Message;
	LoadKnown ();
	EndField ();
	if (m_pNet->IsWiFi ())
	{
		Message = "Saved. Restarting...";
		m_bRestart = TRUE;
	}
	else
	{
		Message = "Saved. USE WI-FI to connect.";
	}
	Say (Message);
}

void CRMNetHost::Key (unsigned nKey)
{
	switch (m_pModel->View)
	{
	case RMNetFiles:
		if (nKey == RMKeyEscape)
		{
			g_Files.bOpen = FALSE;		// the server answers "off" from now on
			m_pModel->View = RMNetMain;
			Say ("The file server is off.");
		}
		else if (nKey == RMKeyEnter)
		{
			const boolean bOn = g_Files.Pin[0] == '\0';
			if (bOn)
			{
				CFilesServer::NewPin ();
			}
			else
			{
				g_Files.Pin[0] = '\0';
				g_Files.nChanges++;
			}
			CRMSettings::Get ()->SetString ("files_pin", bOn ? "1" : "");
			CRMSettings::Get ()->Save ();
			Say (bOn ? "PIN on: a browser asks for it once." : "PIN off.");
			m_bDirty = TRUE;
		}
		return;

	case RMNetZone:
		switch (nKey)
		{
		case RMKeyUp:	m_pModel->nZoneSelected = (m_pModel->nZoneSelected + m_pModel->nZones - 1) % m_pModel->nZones;	break;
		case RMKeyDown:	m_pModel->nZoneSelected = (m_pModel->nZoneSelected + 1) % m_pModel->nZones;			break;
		case RMKeyEnter:
		{
			const TRMZone &Z = g_RMZones[m_pModel->nZoneSelected];
			CRMSettings::Get ()->SetString ("zone", Z.pKey);
			CRMSettings::Get ()->Save ();
			if (CRMClock::Get () != 0)
			{
				CRMClock::Get ()->SetZone (Z.pKey);
			}
			m_pModel->View = RMNetMain;
			break;
		}
		case RMKeyEscape:
			m_pModel->View = RMNetMain;
			break;
		default:
			return;
		}
		m_bDirty = TRUE;
		return;

	case RMNetJoin:
	{
		const int nRows = m_pModel->nList + 1;			// and "Other network"
		switch (nKey)
		{
		case RMKeyUp:	m_pModel->nListSelected = (m_pModel->nListSelected + nRows - 1) % nRows;	break;
		case RMKeyDown:	m_pModel->nListSelected = (m_pModel->nListSelected + 1) % nRows;		break;
		case 'r':
			if (m_pNet->StartScan ())
			{
				m_bScanning = TRUE;
			}
			break;
		case RMKeyEnter:
			if (m_pModel->nListSelected >= m_pModel->nList)
			{
				TypeField (0, "NETWORK NAME");
				return;
			}
			strcpy (m_JoinSSID, m_Scan[m_pModel->nListSelected].SSID);
			if (!m_Scan[m_pModel->nListSelected].bSecured)
			{
				SaveNetwork ("");
				return;
			}
			m_FieldTitleText.Format ("PASSWORD FOR %s", m_JoinSSID);
			TypeField (1, m_FieldTitleText);
			return;
		case RMKeyEscape:
			m_bScanning = FALSE;
			m_pModel->View = RMNetMain;
			break;
		default:
			return;
		}
		m_bDirty = TRUE;
		return;
	}

	case RMNetText:
		switch (nKey)
		{
		case RMKeyBackspace:
			if (m_nText > 0)
			{
				m_Text[--m_nText] = '\0';
			}
			break;
		case RMKeyF1 + 1:		// F2
			m_bHidden = !m_bHidden;
			break;
		case RMKeyEnter:
			if (m_nTextStep == 0)
			{
				if (m_nText == 0)
				{
					return;
				}
				strcpy (m_JoinSSID, m_Text);
				m_FieldTitleText.Format ("PASSWORD FOR %s", m_JoinSSID);
				TypeField (1, m_FieldTitleText);
				return;
			}
			SaveNetwork (m_Text);
			return;
		case RMKeyEscape:
			EndField ();
			return;
		default:
			return;
		}
		m_bDirty = TRUE;
		return;

	case RMNetForget:
		switch (nKey)
		{
		case RMKeyUp:
			m_bConfirm = FALSE;
			m_pModel->nListSelected = (m_pModel->nListSelected + m_pModel->nList - 1) % m_pModel->nList;
			Say (0);
			break;
		case RMKeyDown:
			m_bConfirm = FALSE;
			m_pModel->nListSelected = (m_pModel->nListSelected + 1) % m_pModel->nList;
			Say (0);
			break;
		case RMKeyEnter:
		{
			const char *pName = m_Known[m_pModel->nListSelected];
			CString Message;
			if (!m_bConfirm)
			{
				m_bConfirm = TRUE;
				Message.Format ("Forget %s? Enter: yes. Esc: no.", pName);
				Say (Message);
				return;
			}
			m_bConfirm = FALSE;
			Message.Format (CRMNet::Forget (pName) ? "Forgot %s." : "Could not forget %s.", pName);
			LoadKnown ();
			m_pModel->View = RMNetMain;
			Say (Message);
			return;
		}
		case RMKeyEscape:
			if (m_bConfirm)
			{
				m_bConfirm = FALSE;
				Say (0);
				return;
			}
			m_pModel->View = RMNetMain;
			break;
		default:
			return;
		}
		m_bDirty = TRUE;
		return;

	default:
		break;
	}

	const int nActions = !m_bFull ? 3 : CRMNet::BoardHasEthernet () && CRMNet::BoardHasWiFi () ? 6 : 5;	// as Fill
	m_pModel->nActions = nActions;
	switch (nKey)
	{
	case RMKeyLeft:
	case RMKeyPageUp:	m_pModel->nAction = (m_pModel->nAction + nActions - 1) % nActions;	break;
	case RMKeyRight:
	case RMKeyPageDown:	m_pModel->nAction = (m_pModel->nAction + 1) % nActions;		break;
	case RMKeyEnter:
		switch (m_pModel->nAction)
		{
		case 0:
			if (CRMClock::Get () == 0)
			{
				Say ("No network yet.");
				return;
			}
			CRMClock::Get ()->RequestSync ();
			Say ("Asking the time server...");
			return;
		case 1:
			m_pModel->View = RMNetZone;
			m_pModel->nZoneSelected = 0;
			for (unsigned i = 0; i < g_nRMZones; i++)
			{
				if (CRMClock::Get () != 0 && CRMClock::Get ()->GetZone () == &g_RMZones[i])
				{
					m_pModel->nZoneSelected = (int) i;
				}
			}
			break;
		case 2:
			if (!m_pNet->IsRunning ())
			{
				Say ("No network yet.");
				return;
			}
			if (m_pFilesServer == 0)
			{
				m_pFilesServer = new CFilesServer (m_pNet->GetNet ());	// listens on port 80 from now on
			}
			if (strcmp (CRMSettings::Get ()->GetString ("files_pin", ""), "1") == 0)
			{
				CFilesServer::NewPin ();	// a new PIN at each start (optional, off by default)
			}
			else
			{
				g_Files.Pin[0] = '\0';
			}
			g_Files.bOpen = TRUE;
			m_pModel->View = RMNetFiles;
			break;
		case 3:
			StartJoin ();
			return;
		case 4:
			LoadKnown ();
			if (m_nKnown == 0)
			{
				Say ("No network saved.");
				return;
			}
			for (unsigned i = 0; i < m_nKnown; i++)
			{
				m_List[i] = {m_Known[i], 0, true};
			}
			m_pModel->nList = (int) m_nKnown;
			m_pModel->bOther = false;
			m_pModel->nListSelected = 0;
			m_bConfirm = FALSE;
			m_pModel->View = RMNetForget;
			break;
		default:
		{
			const boolean bWiFi = !m_pNet->IsWiFi ();
			CRMSettings::Get ()->SetString ("net", bWiFi ? "wifi" : "ethernet");
			CRMSettings::Get ()->Save ();
			Say (bWiFi ? "Restarting with Wi-Fi..." : "Restarting on the cable...");
			m_bRestart = TRUE;
			return;
		}
		}
		break;
	default:
		return;
	}
	Say (0);
}
