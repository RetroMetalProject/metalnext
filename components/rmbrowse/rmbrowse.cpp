// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmbrowse: see rmbrowse.h. Moved from apps/metalnext/nxui.cpp (its lists, the ignore list), unchanged but for the
// battery save counted, the types matched at the name's end, the users' files several.
#include "rmbrowse.h"

#include <algorithm>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

std::string RMBrowseCardPath (std::string s)
{
	if (strncasecmp (s.c_str (), "SD:", 3) == 0) s.erase (0, 3);
	while (!s.empty () && s[0] == '/') s.erase (0, 1);
	while (!s.empty () && s.back () == '/') s.pop_back ();
	return s;
}

std::string RMBrowseJoin (const std::string &rDir, const std::string &rName)
{
	return rDir.empty () ? rName : rDir + "/" + rName;
}

std::string RMBrowseParent (const std::string &rDir)
{
	const size_t n = rDir.rfind ('/');
	return n == std::string::npos ? std::string () : rDir.substr (0, n);
}

std::string RMBrowseExt (const std::string &rName)
{
	const size_t n = rName.rfind ('.');
	std::string E = n == std::string::npos ? std::string () : rName.substr (n);
	std::transform (E.begin (), E.end (), E.begin (), ::tolower);
	return E;
}

bool RMBrowseWild (const char *p, const char *s)
{
	for (; *p != '\0'; p++, s++)
	{
		if (*p == '*')
		{
			for (; *s != '\0'; s++) if (RMBrowseWild (p + 1, s)) return true;
			return RMBrowseWild (p + 1, s);
		}
		if (*s == '\0' || tolower ((unsigned char) *p) != tolower ((unsigned char) *s)) return false;
	}
	return *s == '\0';
}

CRMBrowseIgnore::CRMBrowseIgnore (void)
:	m_BuiltIn {"kernel8.img", "kernel8-rpi4.img", "kernel_2712.img", "armstub8-rpi4.bin", "firmware", "APPS", "overlays",
		   "System Volume Information", "$RECYCLE.BIN"}
{
}

void CRMBrowseIgnore::AddBuiltIn (const char *pPath)
{
	m_BuiltIn.push_back (RMBrowseCardPath (pPath));
}

void CRMBrowseIgnore::Read (const TRMBrowseCard &rCard, const char *const *pFiles)
{
	m_User.clear ();
	for (; pFiles != 0 && *pFiles != 0 && rCard.Host != 0; pFiles++)
	{
		FILE *f = fopen (rCard.Host (*pFiles).c_str (), "r");
		char Line[256];
		while (f != 0 && fgets (Line, sizeof Line, f) != 0)
		{
			std::string L = Line;
			while (!L.empty () && (L.back () == '\n' || L.back () == '\r' || L.back () == ' ')) L.pop_back ();
			while (!L.empty () && L[0] == ' ') L.erase (0, 1);
			while (!L.empty () && L[0] == '/') L.erase (0, 1);
			if (!L.empty () && L[0] != '#') m_User.push_back (L);
		}
		if (f != 0) fclose (f);
	}
}

bool CRMBrowseIgnore::Ignored (const std::string &rDir, const std::string &rName) const
{
	if (rName.empty () || rName[0] == '.') return true;
	const std::string Path = RMBrowseJoin (rDir, rName);
	for (const std::string &rB : m_BuiltIn) if (strcasecmp (Path.c_str (), rB.c_str ()) == 0) return true;
	for (const std::string &rP : m_User)
	{
		if (RMBrowseWild (rP.c_str (), rP.find ('/') != std::string::npos ? Path.c_str () : rName.c_str ())) return true;
	}
	return false;
}

CRMBrowseList::CRMBrowseList (const char *const *pExts)
{
	for (; pExts != 0 && *pExts != 0; pExts++)
	{
		std::string E = *pExts;
		std::transform (E.begin (), E.end (), E.begin (), ::tolower);
		m_Exts.push_back (E);
	}
}

bool CRMBrowseList::Shown (const std::string &rName) const
{
	for (const std::string &rE : m_Exts)
	{
		if (rName.size () >= rE.size () && strcasecmp (rName.c_str () + rName.size () - rE.size (), rE.c_str ()) == 0) return true;
	}
	return false;
}

void CRMBrowseList::Read (const TRMBrowseCard &rCard, const CRMBrowseIgnore &rIgnore, const std::string &rSelect)
{
	std::vector<TRMBrowseEntry> All;
	bReadable = rCard.List != 0 && rCard.List (Dir, All);
	Rows.clear ();
	if (!Dir.empty ()) Rows.push_back ({"..", true, 0, 0, false});
	std::vector<TRMBrowseRow> Dirs, Files;
	for (const TRMBrowseEntry &rE : All)
	{
		if (rIgnore.Ignored (Dir, rE.Name)) continue;
		if (rE.bDir)
		{
			Dirs.push_back ({rE.Name, true, 0, 0, false});
		}
		else if (Shown (rE.Name))
		{
			TRMBrowseRow R = {rE.Name, false, rE.nBytes, 0, false};
			const std::string Base = rE.Name.substr (0, rE.Name.rfind ('.'));
			for (const TRMBrowseEntry &rO : All)	// beside it: <name>.st1 ... .stZ, <name>.sav
			{
				if (rO.bDir || rO.Name.size () != Base.size () + 4
				    || strncasecmp (rO.Name.c_str (), Base.c_str (), Base.size ()) != 0) continue;
				R.nSaves += strncasecmp (rO.Name.c_str () + Base.size (), StateExt.c_str (), 3) == 0;
				R.bBattery |= strcasecmp (rO.Name.c_str () + Base.size (), ".sav") == 0;
			}
			Files.push_back (R);
		}
	}
	auto By = [] (const TRMBrowseRow &a, const TRMBrowseRow &b) { return strcasecmp (a.Name.c_str (), b.Name.c_str ()) < 0; };
	std::sort (Dirs.begin (), Dirs.end (), By);
	std::sort (Files.begin (), Files.end (), By);
	Rows.insert (Rows.end (), Dirs.begin (), Dirs.end ());
	Rows.insert (Rows.end (), Files.begin (), Files.end ());
	nSel = 0;
	nTop = 0;
	for (unsigned i = 0; i < Rows.size (); i++)
	{
		if (!rSelect.empty () && strcasecmp (Rows[i].Name.c_str (), rSelect.c_str ()) == 0) nSel = (int) i;
	}
	bRead = true;
}

std::string CRMBrowseList::Enter (const TRMBrowseCard &rCard, const CRMBrowseIgnore &rIgnore)
{
	if (nSel < 0 || nSel >= (int) Rows.size ()) return std::string ();
	const TRMBrowseRow R = Rows[nSel];
	if (R.Name == "..")
	{
		Up (rCard, rIgnore);
		return std::string ();
	}
	if (R.bDir)
	{
		Dir = RMBrowseJoin (Dir, R.Name);
		Read (rCard, rIgnore);
		return std::string ();
	}
	return RMBrowseJoin (Dir, R.Name);
}

void CRMBrowseList::Up (const TRMBrowseCard &rCard, const CRMBrowseIgnore &rIgnore)
{
	if (Dir.empty ()) return;
	const size_t n = Dir.rfind ('/');
	const std::string From = n == std::string::npos ? Dir : Dir.substr (n + 1);
	Dir = RMBrowseParent (Dir);
	Read (rCard, rIgnore, From);
}

std::string CRMBrowseList::Selected (void) const
{
	if (nSel < 0 || nSel >= (int) Rows.size ()) return std::string ();
	return Rows[nSel].Name == ".." ? RMBrowseParent (Dir) : RMBrowseJoin (Dir, Rows[nSel].Name);
}
