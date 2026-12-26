// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmclock: the time by NTP, the zone and its summer time. See rmclock.h.
#include "rmclock.h"

#include <circle/logger.h>
#include <circle/net/dnsclient.h>
#include <circle/net/ipaddress.h>
#include <circle/net/ntpclient.h>
#include <circle/sched/scheduler.h>
#include <circle/timer.h>
#include <circle/util.h>
#include "rmsettings.h"

static const char From[] = "rmclock";

// The CVBS launcher's list: Madrid first
const TRMZone g_RMZones[] =
{
	{"madrid",	"Madrid: CET, UTC+1; summer CEST, UTC+2",	60,	RMZoneRuleEU},
	{"canarias",	"Canarias: WET, UTC; summer WEST, UTC+1",	0,	RMZoneRuleEU},
	{"london",	"London: GMT, UTC; summer BST, UTC+1",		0,	RMZoneRuleEU},
	{"athens",	"Athens: EET, UTC+2; summer EEST, UTC+3",	120,	RMZoneRuleEU},
	{"utc",		"UTC",						0,	RMZoneRuleNone},
	{"newyork",	"New York: EST, UTC-5; summer EDT, UTC-4",	-300,	RMZoneRuleUS},
	{"chicago",	"Chicago: CST, UTC-6; summer CDT, UTC-5",	-360,	RMZoneRuleUS},
	{"denver",	"Denver: MST, UTC-7; summer MDT, UTC-6",	-420,	RMZoneRuleUS},
	{"losangeles",	"Los Angeles: PST, UTC-8; summer PDT, UTC-7",	-480,	RMZoneRuleUS},
	{"tokyo",	"Tokyo: JST, UTC+9",				540,	RMZoneRuleNone},
};
const unsigned g_nRMZones = sizeof g_RMZones / sizeof g_RMZones[0];

CRMClock *CRMClock::s_pThis = 0;
boolean CRMClock::s_bHandedOver = FALSE;

#define HANDOFF_KEY		"clock"
#define HANDOFF_REBOOT_S	5	// from the launcher's start to the next kernel's mount, about

/* ---------------------------------------------------------------- dates (Howard Hinnant's algorithms) */

static int DaysFromCivil (int y, unsigned m, unsigned d)
{
	y -= m <= 2;
	const int era = (y >= 0 ? y : y - 399) / 400;
	const unsigned yoe = (unsigned) (y - era * 400);
	const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
	const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

	return era * 146097 + (int) doe - 719468;
}

static void CivilFromDays (int z, int *py, unsigned *pm, unsigned *pd)
{
	z += 719468;
	const int era = (z >= 0 ? z : z - 146096) / 146097;
	const unsigned doe = (unsigned) (z - era * 146097);
	const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const unsigned mp = (5 * doy + 2) / 153;
	*pd = doy - (153 * mp + 2) / 5 + 1;
	*pm = mp < 10 ? mp + 3 : mp - 9;
	*py = (int) yoe + era * 400 + (*pm <= 2);
}

static unsigned Weekday (int nDays)		// 0 Sunday; 1970-01-01 was a Thursday
{
	return (unsigned) ((nDays % 7 + 7 + 4) % 7);
}

static int LastSunday (int y, unsigned m)
{
	const int nLast = m == 12 ? DaysFromCivil (y + 1, 1, 1) - 1 : DaysFromCivil (y, m + 1, 1) - 1;

	return nLast - (int) Weekday (nLast);
}

static int NthSunday (int y, unsigned m, unsigned n)
{
	const int nFirst = DaysFromCivil (y, m, 1);

	return nFirst + (int) ((7 - Weekday (nFirst)) % 7) + 7 * (int) (n - 1);
}

int CRMClock::Offset (const TRMZone &rZone, unsigned nUniversal)
{
	int y;
	unsigned m, d;
	CivilFromDays ((int) (nUniversal / 86400), &y, &m, &d);
	const long long t = nUniversal;
	long long nStart = 0, nEnd = 0;
	switch (rZone.Rule)
	{
	case RMZoneRuleEU:
		nStart = (long long) LastSunday (y, 3) * 86400 + 3600;
		nEnd = (long long) LastSunday (y, 10) * 86400 + 3600;
		break;
	case RMZoneRuleUS:
		nStart = (long long) NthSunday (y, 3, 2) * 86400 + 7200 - rZone.nStdMinutes * 60;
		nEnd = (long long) NthSunday (y, 11, 1) * 86400 + 7200 - (rZone.nStdMinutes + 60) * 60;
		break;
	default:
		return rZone.nStdMinutes;
	}

	return t >= nStart && t < nEnd ? rZone.nStdMinutes + 60 : rZone.nStdMinutes;
}

void CRMClock::FormatIso (unsigned nTime, CString *pOut)
{
	int y;
	unsigned m, d;
	CivilFromDays ((int) (nTime / 86400), &y, &m, &d);
	const unsigned s = nTime % 86400;
	pOut->Format ("%04d-%02u-%02u %02u:%02u:%02u", y, m, d, s / 3600, s / 60 % 60, s % 60);
}

void CRMClock::FormatDate (unsigned nTime, CString *pOut)
{
	static const char *const Days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday",
					   "Saturday"};
	static const char *const Months[] = {"January", "February", "March", "April", "May", "June", "July",
					     "August", "September", "October", "November", "December"};
	int y;
	unsigned m, d;
	const int nDays = (int) (nTime / 86400);
	CivilFromDays (nDays, &y, &m, &d);
	pOut->Format ("%s %u %s %d", Days[Weekday (nDays)], d, Months[m - 1], y);
}

void CRMClock::FormatHM (unsigned nTime, CString *pOut)
{
	const unsigned s = nTime % 86400;
	pOut->Format ("%02u:%02u", s / 3600, s / 60 % 60);
}

/* ---------------------------------------------------------------- the time across a reboot */

void CRMClock::LeaveTime (void)
{
	if (!HasTime ())
	{
		return;
	}
	CString Time;
	Time.Format ("%u", CTimer::Get ()->GetUniversalTime ());
	CRMSettings::Get ()->SetString (HANDOFF_KEY, Time);
	CRMSettings::Get ()->Save ();
}

void CRMClock::TakeTime (void)
{
	CRMSettings *pSettings = CRMSettings::Get ();
	const char *pTime = pSettings->GetString (HANDOFF_KEY);
	if (pTime[0] == '\0')
	{
		return;
	}
	const unsigned nUniversal = (unsigned) strtoul (pTime, 0, 10) + HANDOFF_REBOOT_S;
	pSettings->SetString (HANDOFF_KEY, "");		// once
	pSettings->Save ();

	const TRMZone *pZone = &g_RMZones[0];
	for (unsigned i = 0; i < g_nRMZones; i++)
	{
		if (strcmp (g_RMZones[i].pKey, pSettings->GetString ("zone", "madrid")) == 0)
		{
			pZone = &g_RMZones[i];
		}
	}
	CTimer *pTimer = CTimer::Get ();
	pTimer->SetTimeZone (Offset (*pZone, nUniversal));
	if (pTimer->SetTime (nUniversal, FALSE))
	{
		s_bHandedOver = TRUE;
		CString Now;
		FormatIso (pTimer->GetLocalTime (), &Now);
		CLogger::Get ()->Write (From, LogNotice, "%s, handed over by the last kernel", (const char *) Now);
	}
}

/* ---------------------------------------------------------------- the task */

CRMClock::CRMClock (CNetSubSystem *pNet)
:	m_pNet (pNet),
	m_pZone (&g_RMZones[0]),
	m_bSyncNow (FALSE),
	m_nSyncs (0),
	m_nSyncedAt (0),
	m_nFailures (0)
{
	s_pThis = this;
	SetName ("rmclock");
	m_Error[0] = '\0';
	const CRMSettings *pSettings = CRMSettings::Get ();
	strncpy (m_Server, pSettings->GetString ("ntp", "pool.ntp.org"), sizeof m_Server - 1);
	m_Server[sizeof m_Server - 1] = '\0';
	SetZone (pSettings->GetString ("zone", "madrid"));
}

boolean CRMClock::SetZone (const char *pKey)
{
	for (unsigned i = 0; i < g_nRMZones; i++)
	{
		if (strcmp (g_RMZones[i].pKey, pKey) == 0)
		{
			m_pZone = &g_RMZones[i];
			ApplyZone ();
			return TRUE;
		}
	}

	return FALSE;
}

unsigned CRMClock::GetSecondsSinceSync (void) const
{
	return m_nSyncs != 0 ? CTimer::Get ()->GetUptime () - m_nSyncedAt : 0;
}

void CRMClock::ApplyZone (void)
{
	if (m_nSyncs == 0)
	{
		return;
	}
	CTimer *pTimer = CTimer::Get ();
	const unsigned nUniversal = pTimer->GetUniversalTime ();
	const int nOffset = Offset (*m_pZone, nUniversal);
	if (nOffset != pTimer->GetTimeZone ())
	{
		pTimer->SetTimeZone (nOffset);
		pTimer->SetTime (nUniversal, FALSE);
		CLogger::Get ()->Write (From, LogNotice, "zone %s, %d min from UTC", m_pZone->pKey, nOffset);
	}
}

void CRMClock::Sync (void)
{
	CIPAddress Server;
	CDNSClient DNS (m_pNet);
	if (!DNS.Resolve (m_Server, &Server))
	{
		strcpy (m_Error, "no DNS answer for the server");
		m_nFailures++;
		return;
	}
	CNTPClient NTP (m_pNet);
	const unsigned nTime = NTP.GetTime (Server);
	if (nTime == 0)
	{
		strcpy (m_Error, "no answer from the server");
		m_nFailures++;
		return;
	}

	CTimer *pTimer = CTimer::Get ();
	pTimer->SetTimeZone (Offset (*m_pZone, nTime));
	if (!pTimer->SetTime (nTime, FALSE))
	{
		strcpy (m_Error, "the clock refused the time");
		m_nFailures++;
		return;
	}
	m_nSyncs++;
	m_nSyncedAt = pTimer->GetUptime ();
	m_nFailures = 0;
	m_Error[0] = '\0';
	CString Now;
	FormatIso (pTimer->GetLocalTime (), &Now);
	CLogger::Get ()->Write (From, LogNotice, "%s from %s (%s)", (const char *) Now, m_Server, m_pZone->pKey);
}

void CRMClock::Run (void)
{
	CScheduler *pScheduler = CScheduler::Get ();
	unsigned nNext = 0;
	for (;;)
	{
		const unsigned nNow = CTimer::Get ()->GetUptime ();
		if (m_bSyncNow || nNow >= nNext)
		{
			m_bSyncNow = FALSE;
			Sync ();
			// the first try often comes before the route answers: again in 5 s, then 30 s, then 5 min
			nNext = CTimer::Get ()->GetUptime ()
				+ (m_nFailures == 0 ? 900 : m_nFailures == 1 ? 5 : m_nFailures < 4 ? 30 : 300);
		}
		ApplyZone ();
		pScheduler->MsSleep (1000);
	}
}
