// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmsettings: the card's settings for every app, `settings.txt` in the card's root: one
// `key value` a line, `#` a comment. (Not `raspmetal.txt`: that is tools/rpi card's manifest.)
// The launcher writes it; every app reads it when rmfiles mounts the card: rminput the players
// (`player1` ... `player4`: a pad's USB port), rmlink's clock the zone (`zone`) and the time server
// (`ntp`); the launcher its list's order (`order`) and recent starts (`recent`).
//
// One instance (Get). Load and Save use FatFs, which yields to the other tasks:
// call them from the main loop.
#ifndef RM_RMSETTINGS_H
#define RM_RMSETTINGS_H

#include <circle/types.h>

#define RMSETTINGS_FILE		"SD:/settings.txt"
#define RMSETTINGS_MAX		32
#define RMSETTINGS_KEY_MAX	23
#define RMSETTINGS_VALUE_MAX	199

class CRMSettings
{
public:
	static CRMSettings *Get (void);

	boolean Load (void);		// FALSE: no file (every key at its default)
	boolean Save (void);		// FALSE: not written

	const char *GetString (const char *pKey, const char *pDefault = "") const;
	void SetString (const char *pKey, const char *pValue);	// "" removes the key

private:
	CRMSettings (void);

	struct TEntry
	{
		char	Key[RMSETTINGS_KEY_MAX + 1];
		char	Value[RMSETTINGS_VALUE_MAX + 1];
	};
	TEntry		m_Entries[RMSETTINGS_MAX];
	unsigned	m_nEntries;

	static CRMSettings s_Settings;
};

#endif
