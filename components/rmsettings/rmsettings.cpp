// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmsettings: the card's settings. See rmsettings.h.
#include "rmsettings.h"

#include <circle/logger.h>
#include <circle/util.h>
#include "rmfatfs.h"

static const char From[] = "rmsettings";

CRMSettings CRMSettings::s_Settings;

CRMSettings::CRMSettings (void)
:	m_nEntries (0)
{
}

CRMSettings *CRMSettings::Get (void)
{
	return &s_Settings;
}

boolean CRMSettings::Load (void)
{
	m_nEntries = 0;
	FIL File;
	if (f_open (&File, RMSETTINGS_FILE, FA_READ) != FR_OK)
	{
		return FALSE;
	}
	char Buffer[RMSETTINGS_MAX * 64];
	UINT nRead = 0;
	f_read (&File, Buffer, sizeof Buffer - 1, &nRead);
	f_close (&File);
	Buffer[nRead] = '\0';

	char *pSave = 0;
	for (char *pLine = strtok_r (Buffer, "\r\n", &pSave); pLine != 0; pLine = strtok_r (0, "\r\n", &pSave))
	{
		char *pValue = strchr (pLine, ' ');
		if (pLine[0] == '#' || pValue == 0)
		{
			continue;
		}
		*pValue++ = '\0';
		SetString (pLine, pValue);
	}
	CLogger::Get ()->Write (From, LogNotice, "%u settings", m_nEntries);

	return TRUE;
}

boolean CRMSettings::Save (void)
{
	// written beside it, then put in its place: a cut-off write leaves the old file
	FIL File;
	if (f_open (&File, RMSETTINGS_FILE ".new", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
	{
		CLogger::Get ()->Write (From, LogError, "cannot write " RMSETTINGS_FILE ".new");
		return FALSE;
	}
	static const char Head[] = "# RetroMetal's settings for every app, written by the launcher\n";
	UINT nWritten;
	boolean bOK = f_write (&File, Head, sizeof Head - 1, &nWritten) == FR_OK;
	for (unsigned i = 0; bOK && i < m_nEntries; i++)
	{
		char Line[RMSETTINGS_KEY_MAX + RMSETTINGS_VALUE_MAX + 4];
		strcpy (Line, m_Entries[i].Key);
		strcat (Line, " ");
		strcat (Line, m_Entries[i].Value);
		strcat (Line, "\n");
		const unsigned n = strlen (Line);
		bOK = f_write (&File, Line, n, &nWritten) == FR_OK && nWritten == n;
	}
	bOK = f_close (&File) == FR_OK && bOK;
	if (!bOK)
	{
		f_unlink (RMSETTINGS_FILE ".new");
		return FALSE;
	}
	f_unlink (RMSETTINGS_FILE);

	return f_rename (RMSETTINGS_FILE ".new", RMSETTINGS_FILE) == FR_OK;
}

const char *CRMSettings::GetString (const char *pKey, const char *pDefault) const
{
	for (unsigned i = 0; i < m_nEntries; i++)
	{
		if (strcmp (m_Entries[i].Key, pKey) == 0)
		{
			return m_Entries[i].Value;
		}
	}

	return pDefault;
}

void CRMSettings::SetString (const char *pKey, const char *pValue)
{
	unsigned i = 0;
	while (i < m_nEntries && strcmp (m_Entries[i].Key, pKey) != 0)
	{
		i++;
	}
	if (pValue[0] == '\0')
	{
		if (i < m_nEntries)
		{
			m_Entries[i] = m_Entries[--m_nEntries];
		}
		return;
	}
	if (i == m_nEntries)
	{
		if (m_nEntries == RMSETTINGS_MAX || strlen (pKey) > RMSETTINGS_KEY_MAX)
		{
			return;
		}
		strcpy (m_Entries[i].Key, pKey);
		m_nEntries++;
	}
	strncpy (m_Entries[i].Value, pValue, RMSETTINGS_VALUE_MAX);
	m_Entries[i].Value[RMSETTINGS_VALUE_MAX] = '\0';
}
