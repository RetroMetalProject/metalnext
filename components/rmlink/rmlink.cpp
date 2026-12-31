// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmlink: the host link over TCP. See rmlink.h.
#include "rmlink.h"
#include "rmclock.h"

#include <circle/bcm2835.h>
#include <circle/bcmpropertytags.h>
#include <circle/cputhrottle.h>
#include <circle/logger.h>
#include <circle/machineinfo.h>
#include <circle/memio.h>
#include <circle/memory.h>
#include <circle/net/in.h>
#include <circle/net/ipaddress.h>
#include <circle/netdevice.h>
#include <circle/sched/scheduler.h>
#include <circle/startup.h>
#include <circle/timer.h>
#include <circle/util.h>

static const char From[] = "rmlink";

CRMLink *CRMLink::s_pThis = 0;

CRMLink::CRMLink (CNetSubSystem *pNet, const char *pApp, const char *pVersion)
:	CTask (TASK_STACK_SIZE, TRUE),		// suspended until the commands below are registered
	m_pNet (pNet),
	m_pApp (pApp),
	m_pVersion (pVersion),
	m_nCommands (0),
	m_pConnection (0),
	m_nLineLength (0),
	m_bRebootAfterReply (FALSE),
	m_bHostSpoke (FALSE),
	m_nBudgetUs (RMLINK_BUDGET_US),
	m_nDeadline (0),
	m_nQueueHead (0),
	m_nQueueUsed (0),
	m_nDropped (0)
{
	s_pThis = this;
	SetName ("rmlink");

	Register ("help", CmdHelp, this, "list the commands");
	Register ("ping", CmdPing, this, "pong");
	Register ("id", CmdId, this, "app, version, board, revision, serial, MAC; changes nothing");
	Register ("info", CmdInfo, this, "uptime, heap, clock, temperature, address, dropped events");
	Register ("reboot", CmdReboot, this, "reboot [tryboot]; with the bootloader on the card, back to it; tryboot: the next boot from tryboot.txt (Pi 4, 5)");
	Register ("cmdline", CmdCmdline, this, "the kernel command line the firmware passed");
	Register ("gpio", CmdGpio, this, "gpio [n]: input levels, read only (nothing is configured)");
	Register ("cpu", CmdCpu, this, "cpu [max|low]: the ARM clock, its limits, the temperature (CCPUThrottle)");
	Register ("bench", CmdBench, this, "bench [ms]: CRC-32 over 64 KB, repeated; blocks the app meanwhile");
#ifndef RMLINK_NO_CLOCK
	Register ("clock", CmdClock, this, "clock [sync | zone <name>]: the time (NTP), its zone, the last sync");
#endif
	Register ("logtail", CmdLog, this, "logtail [lines]: the log's last lines (default 20), joined by ' | '");

	Start ();
}

CRMLink::~CRMLink (void)
{
	s_pThis = 0;
}

boolean CRMLink::Register (const char *pName, TRMLinkHandler *pHandler, void *pParam, const char *pHelp)
{
	if (m_nCommands >= RMLINK_MAX_COMMANDS)
	{
		CLogger::Get ()->Write (From, LogError, "no room for the command %s (RMLINK_MAX_COMMANDS)", pName);
		return FALSE;
	}

	m_Commands[m_nCommands++] = {pName, pHandler, pParam, pHelp};

	return TRUE;
}

void CRMLink::Event (const char *pName, const char *pFormat, ...)
{
	CString Line;
	Line.Format ("@@EVT %s t=%lu", pName, (unsigned long) CTimer::GetClockTicks64 ());
	if (pFormat != 0)
	{
		va_list Args;
		va_start (Args, pFormat);
		CString Values;
		Values.FormatV (pFormat, Args);
		va_end (Args);

		Line.Append (" ");
		Line.Append (Values);
	}
	Line.Append ("\n");

	const unsigned nLength = Line.GetLength ();
	if (m_nQueueUsed + nLength > RMLINK_QUEUE_SIZE)
	{
		m_nDropped++;

		return;
	}

	const char *p = Line;
	unsigned nTail = (m_nQueueHead + m_nQueueUsed) % RMLINK_QUEUE_SIZE;
	for (unsigned i = 0; i < nLength; i++)
	{
		m_Queue[nTail] = p[i];
		nTail = (nTail + 1) % RMLINK_QUEUE_SIZE;
	}
	m_nQueueUsed += nLength;
}

void CRMLink::Run (void)
{
	CScheduler *pScheduler = CScheduler::Get ();

	while (!m_pNet->IsRunning ())
	{
		pScheduler->MsSleep (100);
	}

	CString IP;
	m_pNet->GetConfig ()->GetIPAddress ()->Format (&IP);
	CLogger::Get ()->Write (From, LogNotice, "listening on %s:%u", (const char *) IP, RMLINK_TCP_PORT);

#ifndef RMLINK_NO_CLOCK
	// the time for this app: the board has no clock of its own
	if (CRMClock::Get () == 0)
	{
		new CRMClock (m_pNet);
	}
#endif

	CSocket Listener (m_pNet, IPPROTO_TCP);
	if (   Listener.Bind (RMLINK_TCP_PORT) < 0
	    || Listener.Listen () < 0)
	{
		CLogger::Get ()->Write (From, LogError, "cannot listen on port %u", RMLINK_TCP_PORT);

		return;
	}

	for (;;)
	{
		CIPAddress ForeignIP;
		u16 nForeignPort;
		m_pConnection = Listener.Accept (&ForeignIP, &nForeignPort);
		if (m_pConnection == 0)
		{
			pScheduler->MsSleep (100);
			continue;
		}

		CString Host;
		ForeignIP.Format (&Host);
		CLogger::Get ()->Write (From, LogNotice, "host %s:%u connected", (const char *) Host, nForeignPort);

		Event ("link_up", "transport=tcp host=%s", (const char *) Host);
		m_nLineLength = 0;
		m_bHostSpoke = FALSE;	// a probe that connects and leaves takes no events with it
		Serve ();

		delete m_pConnection;		// closes the connection
		m_pConnection = 0;
		CLogger::Get ()->Write (From, LogNotice, "host disconnected");

		if (m_bRebootAfterReply)
		{
			pScheduler->MsSleep (100);	// let the stack send the FIN
			reboot ();
		}
	}
}

void CRMLink::Serve (void)
{
	CScheduler *pScheduler = CScheduler::Get ();
	u64 nTurnStart = CTimer::GetClockTicks64 ();

	for (;;)
	{
		if (!Flush ())
		{
			return;
		}

		// a long transfer must not hold the app's loop: past the budget, or too close to the app's
		// deadline, yield and go on next turn
		for (;;)
		{
			const u64 nNow = CTimer::GetClockTicks64 ();
			if (   nNow - nTurnStart <= m_nBudgetUs
			    && (m_nDeadline == 0 || nNow + RMLINK_SLICE_US <= m_nDeadline))
			{
				break;
			}
			pScheduler->Yield ();
			nTurnStart = CTimer::GetClockTicks64 ();
		}

		// Circle hands out one whole TCP segment per Receive and drops what doesn't fit the buffer
		// (lib/net/socket.cpp), so the buffer must hold a full Ethernet frame
		char Buffer[FRAME_BUFFER_SIZE];
		int nReceived = m_pConnection->Receive (Buffer, sizeof Buffer, MSG_DONTWAIT);
		if (nReceived < 0)
		{
			return;
		}
		if (nReceived == 0)
		{
			pScheduler->MsSleep (1);
			nTurnStart = CTimer::GetClockTicks64 ();
			continue;
		}

		for (int i = 0; i < nReceived; i++)
		{
			const char ch = Buffer[i];
			if (ch == '\n' || ch == '\r')
			{
				if (m_nLineLength > 0)
				{
					m_Line[m_nLineLength] = '\0';
					HandleLine (m_Line);
					m_nLineLength = 0;

					if (m_bRebootAfterReply)
					{
						Flush ();
						return;
					}
				}
			}
			else if (m_nLineLength < RMLINK_LINE_MAX - 1)
			{
				m_Line[m_nLineLength++] = ch;
			}
		}
	}
}

boolean CRMLink::Flush (void)
{
	while (m_bHostSpoke && m_nQueueUsed > 0)
	{
		unsigned nChunk = m_nQueueUsed;
		if (m_nQueueHead + nChunk > RMLINK_QUEUE_SIZE)
		{
			nChunk = RMLINK_QUEUE_SIZE - m_nQueueHead;	// up to the end of the ring
		}

		if (m_pConnection->Send (m_Queue + m_nQueueHead, nChunk, 0) != (int) nChunk)
		{
			return FALSE;
		}

		m_nQueueHead = (m_nQueueHead + nChunk) % RMLINK_QUEUE_SIZE;
		m_nQueueUsed -= nChunk;
	}

	return TRUE;
}

boolean CRMLink::Send (const char *pText)
{
	const int nLength = strlen (pText);

	return m_pConnection->Send (pText, nLength, 0) == nLength;
}

void CRMLink::HandleLine (char *pLine)
{
	// the command may start anywhere in the line (the host parser does the same with "@@")
	char *pCmd = strstr (pLine, "@@CMD ");
	if (pCmd == 0)
	{
		return;
	}
	if (!m_bHostSpoke)
	{
		m_bHostSpoke = TRUE;
		Flush ();		// the backlog first, then this command's ack
	}

	char *argv[RMLINK_MAX_ARGS + 2];
	int nTokens = 0;
	char *pSave = 0;
	for (char *p = strtok_r (pCmd + 6, " ", &pSave);
	     p != 0 && nTokens < RMLINK_MAX_ARGS + 2;
	     p = strtok_r (0, " ", &pSave))
	{
		argv[nTokens++] = p;
	}
	if (nTokens < 2)
	{
		return;		// no id or no name: nothing to answer to
	}

	const char *pId = argv[0];
	int argc = nTokens - 1;
	char **pArgv = argv + 1;

	CString Reply;
	boolean bOK = FALSE;
	unsigned i;
	for (i = 0; i < m_nCommands; i++)
	{
		if (strcmp (m_Commands[i].pName, pArgv[0]) == 0)
		{
			bOK = (*m_Commands[i].pHandler) (argc, pArgv, &Reply, m_Commands[i].pParam);
			break;
		}
	}
	if (i == m_nCommands)
	{
		Reply.Format ("unknown_command %s", pArgv[0]);
	}

	CString Ack;
	Ack.Format ("@@ACK %s %s", pId, bOK ? "ok" : "err");
	if (Reply.GetLength () > 0)
	{
		Ack.Append (" ");
		Ack.Append (Reply);
	}
	Ack.Append ("\n");
	Send (Ack);
}

boolean CRMLink::CmdHelp (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMLink *pThis = (CRMLink *) pParam;
	for (unsigned i = 0; i < pThis->m_nCommands; i++)
	{
		if (i > 0)
		{
			pReply->Append (" ");
		}
		pReply->Append (pThis->m_Commands[i].pName);
	}

	return TRUE;
}

boolean CRMLink::CmdPing (int argc, char **argv, CString *pReply, void *pParam)
{
	*pReply = "pong";

	return TRUE;
}

boolean CRMLink::CmdId (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMLink *pThis = (CRMLink *) pParam;
	const CMachineInfo *pInfo = CMachineInfo::Get ();

	CString Board (pInfo->GetMachineName ());
	Board.Replace (" ", "_");		// values carry no spaces

	CBcmPropertyTags Tags;
	TPropertyTagSerial Serial;
	CString SerialString ("unknown");
	if (Tags.GetTag (PROPTAG_GET_BOARD_SERIAL, &Serial, sizeof Serial))
	{
		SerialString.Format ("%08X%08X", Serial.Serial[1], Serial.Serial[0]);
	}

	CString MAC ("none");
	CNetDevice *pDevice = CNetDevice::GetNetDevice (0U);
	if (pDevice != 0)
	{
		pDevice->GetMACAddress ()->Format (&MAC);
	}

	pReply->Format ("app=%s ver=%s board=%s rev=%x serial=%s mac=%s", pThis->m_pApp, pThis->m_pVersion,
			(const char *) Board, pInfo->GetRevisionRaw (), (const char *) SerialString,
			(const char *) MAC);

	return TRUE;
}

boolean CRMLink::CmdInfo (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMLink *pThis = (CRMLink *) pParam;

	CBcmPropertyTags Tags;
	TPropertyTagTemperature Temperature;
	Temperature.nTemperatureId = TEMPERATURE_ID;
	unsigned nTemperature = 0;
	if (Tags.GetTag (PROPTAG_GET_TEMPERATURE, &Temperature, sizeof Temperature, 4))
	{
		nTemperature = Temperature.nValue;
	}

	CString IP;
	pThis->m_pNet->GetConfig ()->GetIPAddress ()->Format (&IP);

	pReply->Format ("uptime_ms=%lu heap_free=%lu arm_hz=%u temp_mc=%u ip=%s dropped=%u",
			(unsigned long) (CTimer::GetClockTicks64 () / 1000),
			(unsigned long) CMemorySystem::Get ()->GetHeapFreeSpace (HEAP_ANY),
			CMachineInfo::Get ()->GetClockRate (CLOCK_ID_ARM), nTemperature,
			(const char *) IP, pThis->m_nDropped);

	return TRUE;
}

boolean CRMLink::CmdCmdline (int argc, char **argv, CString *pReply, void *pParam)
{
	CBcmPropertyTags Tags;
	TPropertyTagCommandLine CommandLine;
	if (!Tags.GetTag (PROPTAG_GET_COMMAND_LINE, &CommandLine, sizeof CommandLine))
	{
		*pReply = "unavailable";
		return FALSE;
	}

	// percent-encoded, so that the reply is one token: a space is %20
	const unsigned nLength = CommandLine.Tag.nValueLength & ~VALUE_LENGTH_RESPONSE;
	*pReply = "text=";
	for (unsigned i = 0; i < nLength && i < sizeof CommandLine.String && CommandLine.String[i]; i++)
	{
		const char ch = (char) CommandLine.String[i];
		if (ch == ' ' || ch == '%' || ch == '@' || (u8) ch < 0x21 || (u8) ch > 0x7E)
		{
			CString Hex;
			Hex.Format ("%%%02X", (unsigned) (u8) ch);
			pReply->Append (Hex);
		}
		else
		{
			pReply->Append (ch);
		}
	}

	return TRUE;
}

boolean CRMLink::CmdGpio (int argc, char **argv, CString *pReply, void *pParam)
{
	const u32 nLev0 = read32 (ARM_GPIO_GPLEV0);
	const u32 nLev1 = read32 (ARM_GPIO_GPLEV0 + 4);
	if (argc >= 2)
	{
		unsigned nPin = 0;
		const char *p = argv[1];
		for (; *p >= '0' && *p <= '9' && nPin <= 53; p++)
		{
			nPin = nPin * 10 + (*p - '0');
		}
		if (*p != '\0' || p == argv[1] || nPin > 53)
		{
			*pReply = "usage: gpio [0-53]";
			return FALSE;
		}
		pReply->Format ("gpio%u=%u", nPin, nPin < 32 ? (nLev0 >> nPin) & 1 : (nLev1 >> (nPin - 32)) & 1);
		return TRUE;
	}

	pReply->Format ("lev0=%08X lev1=%08X", nLev0, nLev1);

	return TRUE;
}

boolean CRMLink::CmdCpu (int argc, char **argv, CString *pReply, void *pParam)
{
	CCPUThrottle *pThrottle = CCPUThrottle::Get ();
	if (pThrottle == 0)
	{
		*pReply = "no_throttle (the app has no CCPUThrottle)";
		return FALSE;
	}
	if (argc >= 2)
	{
		TCPUSpeed Speed =   strcmp (argv[1], "max") == 0 ? CPUSpeedMaximum
				  : strcmp (argv[1], "low") == 0 ? CPUSpeedLow : CPUSpeedUnknown;
		if (Speed == CPUSpeedUnknown)
		{
			*pReply = "usage: cpu [max|low]";
			return FALSE;
		}
		pThrottle->SetSpeed (Speed);
	}

	// the firmware's throttling flags: bits 0-3 now, 16-19 since boot (under-voltage, capping,
	// throttled, soft temperature limit)
	CBcmPropertyTags Tags;
	TPropertyTagSimple Throttled;
	Throttled.nValue = 0;
	u32 nThrottled = Tags.GetTag (PROPTAG_GET_THROTTLED, &Throttled, sizeof Throttled, 4) ? Throttled.nValue : 0xFFFFFFFF;

	pReply->Format ("hz=%u min=%u max=%u temp=%u maxtemp=%u dynamic=%d throttled=%X",
			pThrottle->GetClockRate (), pThrottle->GetMinClockRate (), pThrottle->GetMaxClockRate (),
			pThrottle->GetTemperature (), pThrottle->GetMaxTemperature (),
			pThrottle->IsDynamic () ? 1 : 0, nThrottled);

	return TRUE;
}

boolean CRMLink::CmdBench (int argc, char **argv, CString *pReply, void *pParam)
{
	unsigned nMs = 200;
	if (argc >= 2)
	{
		nMs = 0;
		for (const char *p = argv[1]; *p >= '0' && *p <= '9' && nMs <= 30000; p++)
		{
			nMs = nMs * 10 + (*p - '0');
		}
		if (nMs == 0 || nMs > 30000)
		{
			*pReply = "usage: bench [ms], up to 30000";
			return FALSE;
		}
	}

	// a fixed integer workload: table CRC-32 over 64 KB, as many times as fit in nMs
	static u32 s_Table[256];
	static u8 s_Data[65536];
	for (u32 i = 0; i < 256; i++)
	{
		u32 c = i;
		for (unsigned k = 0; k < 8; k++)
		{
			c = c & 1 ? 0xEDB88320U ^ (c >> 1) : c >> 1;
		}
		s_Table[i] = c;
	}
	for (unsigned i = 0; i < sizeof s_Data; i++)
	{
		s_Data[i] = (u8) (i * 7 + 3);
	}

	const u64 nStart = CTimer::GetClockTicks64 ();
	u64 nNow = nStart;
	unsigned nRounds = 0;
	u32 nCRC = 0;
	while (nNow - nStart < nMs * 1000ULL)
	{
		u32 c = ~nCRC;
		for (unsigned i = 0; i < sizeof s_Data; i++)
		{
			c = s_Table[(c ^ s_Data[i]) & 0xFF] ^ (c >> 8);
		}
		nCRC = ~c;
		nRounds++;
		nNow = CTimer::GetClockTicks64 ();
	}
	const unsigned nUs = (unsigned) (nNow - nStart);
	const unsigned nKBps = (unsigned) ((u64) nRounds * 64 * 1000000ULL / nUs);

	CCPUThrottle *pThrottle = CCPUThrottle::Get ();
	pReply->Format ("crc32_kbps=%u rounds=%u us=%u hz=%u temp=%u check=%08X", nKBps, nRounds, nUs,
			pThrottle != 0 ? pThrottle->GetClockRate () : 0, pThrottle != 0 ? pThrottle->GetTemperature () : 0,
			nCRC);

	return TRUE;
}

boolean CRMLink::CmdReboot (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMLink *pThis = (CRMLink *) pParam;
	pThis->m_bRebootAfterReply = TRUE;	// after the ack has gone out (Serve, Run)
	*pReply = "rebooting";
	// `reboot tryboot` (the Pi 4 and 5's boot ROM): the next boot alone reads the card's tryboot.txt in place of config.txt,
	// then a power cycle is back to config.txt: a kernel that has no way back to the launcher, tried once. The firmware's
	// reboot flags (Linux's RPI_FIRMWARE_SET_REBOOT_FLAGS, bit 0)
	if (argc >= 2 && strcmp (argv[1], "tryboot") == 0)
	{
		struct TRebootFlags
		{
			TPropertyTag	Tag;
			u32		nFlags;
		}
		Flags;
		Flags.nFlags = 1;
		CBcmPropertyTags Tags;
		*pReply = Tags.GetTag (0x00038064, &Flags, sizeof Flags, 4) ? "rebooting tryboot=set" : "rebooting tryboot=refused";
	}

	return TRUE;
}

#ifndef RMLINK_NO_CLOCK
boolean CRMLink::CmdClock (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMClock *pClock = CRMClock::Get ();
	if (pClock == 0)
	{
		*pReply = "no_network_yet";
		return FALSE;
	}
	if (argc >= 2 && strcmp (argv[1], "sync") == 0)
	{
		pClock->RequestSync ();
	}
	else if (argc >= 3 && strcmp (argv[1], "zone") == 0)
	{
		if (!pClock->SetZone (argv[2]))
		{
			pReply->Format ("unknown_zone %s", argv[2]);
			return FALSE;
		}
	}
	else if (argc >= 2)
	{
		*pReply = "usage: clock [sync | zone <name>]";
		return FALSE;
	}

	CString Local;
	CRMClock::FormatIso (CTimer::Get ()->GetLocalTime (), &Local);
	Local.Replace (" ", "T");
	CString Error (pClock->GetError ());
	Error.Replace (" ", "_");
	pReply->Format ("known=%d local=%s zone=%s offset_min=%d synced_s_ago=%u server=%s error=%s",
			pClock->IsKnown () ? 1 : 0, (const char *) Local, pClock->GetZone ()->pKey,
			CTimer::Get ()->GetTimeZone (), pClock->GetSecondsSinceSync (), pClock->GetServer (),
			Error.GetLength () != 0 ? (const char *) Error : "-");

	return TRUE;
}
#endif

// The logger's last lines: the log goes to the serial port, which may have nothing on it. Read takes
// from the ring's oldest end, so the whole ring is read: a shorter buffer gave stale lines once the
// ring held more than it
boolean CRMLink::CmdLog (int argc, char **argv, CString *pReply, void *pParam)
{
	static char Log[LOGGER_BUFSIZE + 1];
	const int n = CLogger::Get ()->Read (Log, sizeof Log - 1, FALSE);
	Log[n > 0 ? n : 0] = '\0';
	int nWanted = argc >= 2 ? atoi (argv[1]) : 20;
	if (nWanted < 1 || nWanted > 60)
	{
		nWanted = 20;
	}
	// back from the end over nWanted line breaks
	const char *pStart = Log;
	int nLines = 0;
	for (int i = n - 2; i >= 0; i--)
	{
		if (Log[i] == '\n' && ++nLines == nWanted)
		{
			pStart = Log + i + 1;
			break;
		}
	}
	CString Text (pStart);
	Text.Replace ("\r", "");
	Text.Replace ("\n", " | ");
	Text.Replace ("@", "_");		// the protocol's marker
	*pReply = Text;

	return TRUE;
}
