// SPDX-License-Identifier: GPL-3.0-or-later
//
// rmnet: Ethernet or Wi-Fi for every app. See rmnet.h.
//
// The `brcmf_*_le` structures below are Broadcom's (the chip's scan results), as in Circle's
// addon/wlan/hostap/src/drivers/driver_circle.cpp:
//
//   Copyright (c) 2012 Broadcom Corporation
//
//   Permission to use, copy, modify, and/or distribute this software for any purpose with or without
//   fee is hereby granted, provided that the above copyright notice and this permission notice appear
//   in all copies.
//
//   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS
//   SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE
//   AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
//   WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT,
//   NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF
//   THIS SOFTWARE.
#include "rmnet.h"

#include <circle/logger.h>
#include <circle/machineinfo.h>
#include <circle/netdevice.h>
#include <circle/string.h>
#include <circle/timer.h>
#include <circle/util.h>
#include <wlan/bcm4343.h>
#include <wlan/hostap/wpa_supplicant/wpasupplicant.h>
#include "rmfatfs.h"
#include "rmsettings.h"

extern "C" int pbkdf2_sha1 (const char *passphrase, const u8 *ssid, size_t ssid_len, int iterations,
			    u8 *buf, size_t buflen);		// hostap's src/crypto/sha1-pbkdf2.c

static const char From[] = "rmnet";

CRMNet *CRMNet::s_pThis = 0;

struct brcmf_bss_info_le
{
	u32 version;
	u32 length;
	u8 BSSID[6];
	u16 beacon_period;
	u16 capability;
	u8 SSID_len;
	u8 SSID[32];
	struct
	{
		u32 count;
		u8 rates[16];
	} rateset;
	u16 chanspec;
	u16 atim_window;
	u8 dtim_period;
	u16 RSSI;
	s8 phy_noise;
	u8 n_cap;
	u32 nbss_cap;
	u8 ctl_ch;
	u32 reserved32[1];
	u8 flags;
	u8 reserved[3];
	u8 basic_mcs[16];
	u16 ie_offset;
	u32 ie_length;
	u16 SNR;
};

struct brcmf_escan_result_le
{
	u32 buflen;
	u32 version;
	u16 sync_id;
	u16 bss_count;
	struct brcmf_bss_info_le bss_info_le;
};

#define BRCMF_BSS_INFO_VERSION	109
#define CAPABILITY_PRIVACY	0x0010

CRMNet::CRMNet (void)
:	m_pWLAN (0),
	m_pNet (0),
	m_pSupplicant (0),
	m_bWiFi (FALSE),
	m_nScanUntil (0),
	m_nFound (0),
	m_nMessages (0),
	m_nBSS (0),
	m_nShort (0),
	m_nVersion (0),
	m_nHidden (0)
{
	s_pThis = this;
}

CRMNet::~CRMNet (void)
{
}

// "192.168.15.250" into four bytes; FALSE if it isn't one
boolean CRMNet::ParseIP (const char *pText, u8 *pIP)
{
	for (unsigned i = 0; i < 4; i++)
	{
		if (*pText < '0' || *pText > '9')
		{
			return FALSE;
		}
		unsigned n = 0;
		while (*pText >= '0' && *pText <= '9')
		{
			n = n * 10 + (*pText++ - '0');
		}
		if (n > 255 || (i < 3 && *pText++ != '.'))
		{
			return FALSE;
		}
		pIP[i] = (u8) n;
	}

	return *pText == '\0';
}

boolean CRMNet::BoardHasEthernet (void)
{
	switch (CMachineInfo::Get ()->GetMachineModel ())
	{
	case MachineModel3B:
	case MachineModel3BPlus:
	case MachineModel4B:
	case MachineModel400:
	case MachineModel5:
	case MachineModel500:
		return TRUE;
	default:
		return FALSE;
	}
}

boolean CRMNet::BoardHasWiFi (void)
{
	switch (CMachineInfo::Get ()->GetMachineModel ())
	{
	case MachineModelZeroW:
	case MachineModelZero2W:
	case MachineModel3B:
	case MachineModel3APlus:
	case MachineModel3BPlus:
	case MachineModel4B:
	case MachineModel400:
	case MachineModel5:
	case MachineModel500:
		return TRUE;
	default:
		return FALSE;
	}
}

boolean CRMNet::StartChip (void)
{
	if (m_pWLAN != 0)
	{
		return TRUE;
	}
	m_pWLAN = new CBcm4343Device (RMNET_FIRMWARE);
	if (m_pWLAN == 0 || !m_pWLAN->Initialize ())
	{
		CLogger::Get ()->Write (From, LogError, "the Wi-Fi chip did not start (firmware in " RMNET_FIRMWARE "?)");
		delete m_pWLAN;
		m_pWLAN = 0;
		return FALSE;
	}

	return TRUE;
}

boolean CRMNet::Initialize (void)
{
	const char *pNet = CRMSettings::Get ()->GetString ("net");
	m_bWiFi =    BoardHasWiFi ()
		  && (strcmp (pNet, "wifi") == 0 || (!BoardHasEthernet () && strcmp (pNet, "ethernet") != 0));

	if (!m_bWiFi)
	{
		if (!BoardHasEthernet ())
		{
			CLogger::Get ()->Write (From, LogError, "no network on this board");
			return FALSE;
		}
		m_pNet = new CNetSubSystem (0, 0, 0, 0, RMNET_HOSTNAME, NetDeviceTypeEthernet);
		CLogger::Get ()->Write (From, LogNotice, "Ethernet");

		return m_pNet != 0 && m_pNet->Initialize (FALSE);	// the chip appears through USB later
	}

	if (!StartChip ())
	{
		m_bWiFi = FALSE;
		return FALSE;
	}
	// a fixed address (`wifi_ip`, `wifi_gw`, `wifi_dns`, `wifi_mask` in the settings), else DHCP
	static u8 IP[4], Mask[4], Gateway[4], DNS[4];
	const CRMSettings *pSettings = CRMSettings::Get ();
	const boolean bStatic =    ParseIP (pSettings->GetString ("wifi_ip"), IP)
				&& ParseIP (pSettings->GetString ("wifi_gw"), Gateway);
	if (bStatic)
	{
		if (!ParseIP (pSettings->GetString ("wifi_mask"), Mask))
		{
			ParseIP ("255.255.255.0", Mask);
		}
		if (!ParseIP (pSettings->GetString ("wifi_dns"), DNS))
		{
			memcpy (DNS, Gateway, sizeof DNS);
		}
		CLogger::Get ()->Write (From, LogNotice, "Wi-Fi: the fixed address %s", pSettings->GetString ("wifi_ip"));
	}
	m_pNet = bStatic ? new CNetSubSystem (IP, Mask, Gateway, DNS, RMNET_HOSTNAME, NetDeviceTypeWLAN)
			 : new CNetSubSystem (0, 0, 0, 0, RMNET_HOSTNAME, NetDeviceTypeWLAN);
	if (m_pNet == 0 || !m_pNet->Initialize (FALSE))
	{
		return FALSE;
	}
	char Known[1][RMNET_SSID_MAX + 1];
	if (GetKnown (Known, 1) == 0)
	{
		CLogger::Get ()->Write (From, LogNotice, "Wi-Fi: no network saved (the launcher's NETWORK, JOIN)");
		return TRUE;
	}
	m_pSupplicant = new CWPASupplicant (RMNET_CONFIG);
	if (m_pSupplicant == 0 || !m_pSupplicant->Initialize ())
	{
		CLogger::Get ()->Write (From, LogError, "the WPA supplicant did not start");
		return FALSE;
	}
	CLogger::Get ()->Write (From, LogNotice, "Wi-Fi: joining");

	return TRUE;
}

boolean CRMNet::IsWiFiConnected (void) const
{
	return m_pSupplicant != 0 && CWPASupplicant::IsConnected ();
}

/* ---------------------------------------------------------------- scanning */

boolean CRMNet::StartScan (void)
{
	if (m_pSupplicant != 0 || !BoardHasWiFi () || !StartChip ())
	{
		return FALSE;
	}
	u8 Buffer[FRAME_BUFFER_SIZE];
	unsigned nLength;
	while (m_pWLAN->ReceiveScanResult (Buffer, &nLength))
	{
		// an earlier scan's
	}
	m_pWLAN->Control ("country " RMNET_COUNTRY);	// channels 12 and 13
	m_nFound = 0;
	m_nMessages = m_nBSS = m_nShort = m_nVersion = m_nHidden = 0;
	if (!m_pWLAN->Control ("escan %u", 5))
	{
		return FALSE;
	}
	m_nScanUntil = CTimer::GetClockTicks64 () + 5500000;

	return TRUE;
}

unsigned CRMNet::PollScan (TRMWiFiNetwork *pList, unsigned nMax, boolean *pDone)
{
	*pDone = m_pWLAN == 0 || CTimer::GetClockTicks64 () >= m_nScanUntil;
	if (*pDone && m_pWLAN != 0 && m_nScanUntil != 0)
	{
		m_pWLAN->Control ("escan 0");		// "escan n" repeats every n seconds until stopped
		m_nScanUntil = 0;
	}
	u8 Buffer[FRAME_BUFFER_SIZE];
	unsigned nLength;
	while (m_pWLAN != 0 && m_pWLAN->ReceiveScanResult (Buffer, &nLength))
	{
		m_nMessages++;
		if (nLength < sizeof (brcmf_escan_result_le))
		{
			m_nShort++;			// the scan's last message has no network
			continue;
		}
		const brcmf_escan_result_le *pResult = (const brcmf_escan_result_le *) Buffer;
		const u8 *pBSS = (const u8 *) &pResult->bss_info_le;
		for (unsigned i = 0; i < pResult->bss_count; i++)
		{
			const brcmf_bss_info_le *pInfo = (const brcmf_bss_info_le *) pBSS;
			if (   pBSS + sizeof *pInfo > Buffer + nLength
			    || pInfo->version != BRCMF_BSS_INFO_VERSION || pInfo->length < sizeof *pInfo)
			{
				m_nVersion++;
				break;
			}
			pBSS += pInfo->length;
			m_nBSS++;
			if (pInfo->SSID_len == 0 || pInfo->SSID_len > RMNET_SSID_MAX || pInfo->SSID[0] == '\0')
			{
				m_nHidden++;
				continue;			// hidden
			}
			char SSID[RMNET_SSID_MAX + 1];
			memcpy (SSID, pInfo->SSID, pInfo->SSID_len);
			SSID[pInfo->SSID_len] = '\0';
			const int nRSSI = (s16) pInfo->RSSI;

			// each name once, the strongest
			unsigned j = 0;
			while (j < m_nFound && strcmp (m_Found[j].SSID, SSID) != 0)
			{
				j++;
			}
			if (j == m_nFound)
			{
				if (m_nFound == sizeof m_Found / sizeof m_Found[0])
				{
					continue;
				}
				m_nFound++;
				m_Found[j].nRSSI = -1000;
			}
			if (nRSSI > m_Found[j].nRSSI)
			{
				strcpy (m_Found[j].SSID, SSID);
				m_Found[j].nRSSI = nRSSI;
				m_Found[j].bSecured = (pInfo->capability & CAPABILITY_PRIVACY) != 0;
				m_Found[j].nChannel = pInfo->chanspec & 0xFF;
			}
		}
	}

	// strongest first
	for (unsigned i = 1; i < m_nFound; i++)
	{
		for (unsigned j = i; j > 0 && m_Found[j].nRSSI > m_Found[j - 1].nRSSI; j--)
		{
			const TRMWiFiNetwork Network = m_Found[j];
			m_Found[j] = m_Found[j - 1];
			m_Found[j - 1] = Network;
		}
	}
	const unsigned n = m_nFound < nMax ? m_nFound : nMax;
	for (unsigned i = 0; i < n; i++)
	{
		pList[i] = m_Found[i];
	}

	return n;
}

boolean CRMNet::Control (const char *pCommand)
{
	return BoardHasWiFi () && StartChip () && m_pWLAN->Control ("%s", pCommand);
}

void CRMNet::GetScanStats (unsigned *pMessages, unsigned *pBSS, unsigned *pShort, unsigned *pVersion,
			   unsigned *pHidden) const
{
	*pMessages = m_nMessages;
	*pBSS = m_nBSS;
	*pShort = m_nShort;
	*pVersion = m_nVersion;
	*pHidden = m_nHidden;
}

/* ---------------------------------------------------------------- wpa_supplicant.conf */

// The file is ours: a header, country=, then network={ ... } blocks, one `ssid=` in each
#define CONFIG_MAX	4096

static unsigned ReadConfig (char *pBuffer)
{
	FIL File;
	UINT nRead = 0;
	if (f_open (&File, RMNET_CONFIG, FA_READ) == FR_OK)
	{
		f_read (&File, pBuffer, CONFIG_MAX - 1, &nRead);
		f_close (&File);
	}
	pBuffer[nRead] = '\0';

	return nRead;
}

static int HexValue (char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// The SSID of a block's `ssid=` line: "quoted" or hex
static boolean BlockSSID (const char *pBlock, const char *pEnd, char *pSSID)
{
	const char *p = strstr (pBlock, "ssid=");
	if (p == 0 || p >= pEnd)
	{
		return FALSE;
	}
	p += 5;
	unsigned n = 0;
	if (*p == '"')
	{
		for (p++; p < pEnd && *p != '"' && *p != '\n' && n < RMNET_SSID_MAX; p++)
		{
			pSSID[n++] = *p;
		}
	}
	else
	{
		for (; p + 1 < pEnd && HexValue (p[0]) >= 0 && HexValue (p[1]) >= 0 && n < RMNET_SSID_MAX; p += 2)
		{
			pSSID[n++] = (char) (HexValue (p[0]) * 16 + HexValue (p[1]));
		}
	}
	pSSID[n] = '\0';

	return n != 0;
}

// Each block: calls back with its start, its end (after the "}\n") and its SSID
template <class F> static void ForEachBlock (const char *pText, F Function)
{
	for (const char *p = strstr (pText, "network={"); p != 0; p = strstr (p, "network={"))
	{
		const char *pClose = strstr (p, "\n}");
		const char *pEnd = pClose != 0 ? pClose + 2 : p + strlen (p);
		if (*pEnd == '\n')
		{
			pEnd++;
		}
		char SSID[RMNET_SSID_MAX + 1];
		if (BlockSSID (p, pEnd, SSID))
		{
			Function (p, pEnd, SSID);
		}
		p = pEnd;
	}
}

unsigned CRMNet::GetKnown (char Names[][RMNET_SSID_MAX + 1], unsigned nMax)
{
	char *pText = new char[CONFIG_MAX];
	if (pText == 0)
	{
		return 0;
	}
	ReadConfig (pText);
	unsigned n = 0;
	ForEachBlock (pText, [&] (const char *, const char *, const char *pSSID)
	{
		if (n < nMax)
		{
			strcpy (Names[n++], pSSID);
		}
	});
	delete [] pText;

	return n;
}

static boolean WriteConfig (const char *pText)
{
	FIL File;
	if (f_open (&File, RMNET_CONFIG ".new", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
	{
		return FALSE;
	}
	UINT nWritten = 0;
	const UINT nLength = strlen (pText);
	boolean bOK = f_write (&File, pText, nLength, &nWritten) == FR_OK && nWritten == nLength;
	bOK = f_close (&File) == FR_OK && bOK;
	if (!bOK)
	{
		f_unlink (RMNET_CONFIG ".new");
		return FALSE;
	}
	f_unlink (RMNET_CONFIG);

	return f_rename (RMNET_CONFIG ".new", RMNET_CONFIG) == FR_OK;
}

// `wifi_band 2.4` in the settings: every network joined on 2.4 GHz only (freq_list), the 5 GHz
// access points of the same name left aside (a network associated on 5530 MHz but gave no DHCP answer; under
// test)
#define FREQ_LIST_24	"\tfreq_list=2412 2417 2422 2427 2432 2437 2442 2447 2452 2457 2462 2467 2472\n"

static boolean Band24 (void)
{
	return strcmp (CRMSettings::Get ()->GetString ("wifi_band"), "2.4") == 0;
}

// A block as it is to be written: its freq_list line removed, and put back after "network={" if
// Band24 ()
static void AppendBlock (char *pOut, const char *pStart, const char *pEnd)
{
	for (const char *p = pStart; p < pEnd; )
	{
		const char *pLineEnd = p;
		while (pLineEnd < pEnd && *pLineEnd != '\n')
		{
			pLineEnd++;
		}
		if (pLineEnd < pEnd)
		{
			pLineEnd++;
		}
		if (strncmp (p, "\tfreq_list=", 11) != 0)
		{
			strncat (pOut, p, pLineEnd - p);
		}
		if (strncmp (p, "network={", 9) == 0 && Band24 ())
		{
			strcat (pOut, FREQ_LIST_24);
		}
		p = pLineEnd;
	}
}

// The file with pNewBlock first (or none) and without pDrop's block
static boolean Rewrite (const char *pNewBlock, const char *pDrop)
{
	char *pOld = new char[CONFIG_MAX];
	char *pNew = new char[CONFIG_MAX + 512];
	if (pOld == 0 || pNew == 0)
	{
		delete [] pOld;
		delete [] pNew;
		return FALSE;
	}
	ReadConfig (pOld);
	strcpy (pNew, "# Written by the RetroMetal launcher: the Wi-Fi networks every app joins.\n"
		      "# Each psk is the key derived from the network's password, not the password.\n"
		      "country=" RMNET_COUNTRY "\n");
	if (pNewBlock != 0)
	{
		AppendBlock (pNew, pNewBlock, pNewBlock + strlen (pNewBlock));
	}
	unsigned nKept = 0;
	ForEachBlock (pOld, [&] (const char *pStart, const char *pEnd, const char *pSSID)
	{
		if (strcmp (pSSID, pDrop) != 0 && nKept < RMNET_KNOWN_MAX - (pNewBlock != 0 ? 1 : 0)
		    && strlen (pNew) + (pEnd - pStart) + sizeof FREQ_LIST_24 < CONFIG_MAX)
		{
			AppendBlock (pNew, pStart, pEnd);
			nKept++;
		}
	});
	const boolean bOK = WriteConfig (pNew);
	delete [] pOld;
	delete [] pNew;

	return bOK;
}

boolean CRMNet::Save (const char *pSSID, const char *pPassword)
{
	const unsigned nSSID = strlen (pSSID);
	if (nSSID == 0 || nSSID > RMNET_SSID_MAX)
	{
		return FALSE;
	}
	static const char Hex[] = "0123456789abcdef";

	// ssid="name", or hex when the name has a quote, a backslash or a byte outside printable ASCII
	CString Block ("network={\n\tssid=");
	boolean bPlain = TRUE;
	for (const char *p = pSSID; *p != '\0'; p++)
	{
		bPlain = bPlain && *p >= ' ' && *p <= '~' && *p != '"' && *p != '\\';
	}
	if (bPlain)
	{
		Block.Append ("\"");
		Block.Append (pSSID);
		Block.Append ("\"");
	}
	else
	{
		for (const char *p = pSSID; *p != '\0'; p++)
		{
			const char Pair[3] = {Hex[(u8) *p >> 4], Hex[(u8) *p & 15], '\0'};
			Block.Append (Pair);
		}
	}
	Block.Append ("\n");

	const unsigned nPassword = strlen (pPassword);
	if (nPassword == 0)
	{
		Block.Append ("\tkey_mgmt=NONE\n");
	}
	else
	{
		if (nPassword < 8 || nPassword > 63)
		{
			return FALSE;			// WPA's passphrases are 8 to 63 characters
		}
		u8 Key[32];
		if (pbkdf2_sha1 (pPassword, (const u8 *) pSSID, nSSID, 4096, Key, sizeof Key) != 0)
		{
			return FALSE;
		}
		Block.Append ("\tpsk=");
		for (unsigned i = 0; i < sizeof Key; i++)
		{
			const char Pair[3] = {Hex[Key[i] >> 4], Hex[Key[i] & 15], '\0'};
			Block.Append (Pair);
		}
		Block.Append ("\n");
		memset (Key, 0, sizeof Key);
	}
	Block.Append ("}\n");

	const boolean bOK = Rewrite (Block, pSSID);
	CLogger::Get ()->Write (From, LogNotice, "%s saved: %s", pSSID, bOK ? "ok" : "failed");

	return bOK;
}

boolean CRMNet::Forget (const char *pSSID)
{
	return Rewrite (0, pSSID);
}

boolean CRMNet::ApplyBand (void)
{
	return Rewrite (0, "");
}
