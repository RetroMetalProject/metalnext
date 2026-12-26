// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmclock: the time for every app. The board has no real-time clock, so each app sets its
// own by NTP once its network is up: rmlink starts this task then. It asks the server in the card's
// settings (`ntp`, default pool.ntp.org) at once, then every 15 minutes (after a failure: 5 s, 30 s,
// then 5 minutes), and keeps Circle's clock in the zone of the settings (`zone`, default madrid) with
// its summer time. FatFs dates files from that clock.
//
// Circle's CTimer keeps local time: a change of offset (summer time, another zone) reads the universal
// time, sets the new offset and sets the universal time back.
#ifndef RM_RMCLOCK_H
#define RM_RMCLOCK_H

#include <circle/net/netsubsystem.h>
#include <circle/sched/task.h>
#include <circle/string.h>
#include <circle/types.h>

enum TRMZoneRule
{
	RMZoneRuleNone,
	RMZoneRuleEU,		// last Sunday of March to last Sunday of October, at 01:00 UTC
	RMZoneRuleUS		// second Sunday of March to first Sunday of November, at 02:00 local
};

struct TRMZone
{
	const char	*pKey;		// "madrid", in the settings
	const char	*pLabel;	// "Madrid: CET, UTC+1; summer CEST, UTC+2"
	int		nStdMinutes;	// standard time's offset from UTC
	TRMZoneRule	Rule;		// summer time: an hour more
};

extern const TRMZone g_RMZones[];
extern const unsigned g_nRMZones;

class CRMClock : public CTask
{
public:
	CRMClock (CNetSubSystem *pNet);

	static CRMClock *Get (void)		{ return s_pThis; }	// 0 until the network is up

	void Run (void) override;

	void RequestSync (void)			{ m_bSyncNow = TRUE; }
	boolean SetZone (const char *pKey);	// applies it now; the caller saves the setting
	const TRMZone *GetZone (void) const	{ return m_pZone; }

	boolean IsKnown (void) const		{ return m_nSyncs != 0; }
	unsigned GetSecondsSinceSync (void) const;	// 0 if never
	const char *GetServer (void) const	{ return m_Server; }
	const char *GetError (void) const	{ return m_Error; }	// the last failure, or ""

	// The time handed to the next kernel: rmapps leaves it in the settings before a reboot
	// into another app; rmfiles takes it when it mounts the card, adds the reboot's seconds, and removes
	// it, so a later power-on doesn't take a stale time. Until NTP answers, it is the app's time.
	static void LeaveTime (void);
	static void TakeTime (void);
	static boolean HasTime (void)		{ return s_bHandedOver || (s_pThis != 0 && s_pThis->IsKnown ()); }

	// The zone's offset at this universal time, in minutes
	static int Offset (const TRMZone &rZone, unsigned nUniversal);
	// "2025-11-23 23:05:09", "Sunday 23 November 2025", "23:05"
	static void FormatIso (unsigned nTime, CString *pOut);
	static void FormatDate (unsigned nTime, CString *pOut);
	static void FormatHM (unsigned nTime, CString *pOut);

private:
	void Sync (void);
	void ApplyZone (void);

private:
	CNetSubSystem		*m_pNet;
	const TRMZone		*m_pZone;
	char			m_Server[64];
	char			m_Error[48];
	volatile boolean	m_bSyncNow;
	unsigned		m_nSyncs;
	unsigned		m_nSyncedAt;	// uptime, seconds
	unsigned		m_nFailures;

	static CRMClock		*s_pThis;
	static boolean		s_bHandedOver;
};

#endif
