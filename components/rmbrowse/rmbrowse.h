// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmbrowse: lists that browse the card a folder at a time (MetalNext's PROGRAMS and IMAGES made
// every app's; moved from apps/metalnext/nxui.cpp). No drawing: rmlook draws the rows. The same code on the PC and the
// Pi: the card is reached through TRMBrowseCard (the Pi's: FatFs; the PC's drafts and tests: a folder).
//
// - A list shows the files of its types (suffixes matched at the name's end, in any case: ".nex", ".png" for a
//   .p8.png) and every folder, folders first, each A to Z (case aside); ".." on top but at the card's root.
// - Hidden: names starting with '.'; the built-in entries (the root's kernels and armstub, firmware/, APPS/, overlays/,
//   System Volume Information, $RECYCLE.BIN; an app may add its own, MetalNext's METALNEXT/system); the user's ignore
//   files' entries (the card's root ignore.txt for every app, an app's own too, MetalNext's
//   METALNEXT/ignore.txt): a name (in every folder) or a path (with a '/'), '*' any characters, '#' a comment line.
// - Each file counts its states beside it (<name>.st1 to .stZ: one character after ".st") and its battery save
//   (<name>.sav), the platform's names.
// - Moving: Enter opens a folder or gives a file's card path; Up goes to the folder above with the one left selected.
//
// Card paths have no "SD:" and no slash at either end: "" is the root, "METALNEXT/GAMES" a folder.
#ifndef RM_RMBROWSE_H
#define RM_RMBROWSE_H

#include <string>
#include <vector>

struct TRMBrowseEntry
{
	std::string		Name;
	bool			bDir;
	unsigned long long	nBytes;
};

// The card: a folder's entries by its card path, false if it can't be read; the path a card path is opened by (the
// Pi: "SD:/" and the path; the PC: under a folder)
struct TRMBrowseCard
{
	bool (*List) (const std::string &rDir, std::vector<TRMBrowseEntry> &rOut);
	std::string (*Host) (const std::string &rPath);
};

std::string RMBrowseCardPath (std::string s);		// "SD:/METALNEXT/x.nex/" to "METALNEXT/x.nex"
std::string RMBrowseJoin (const std::string &rDir, const std::string &rName);
std::string RMBrowseParent (const std::string &rDir);
std::string RMBrowseExt (const std::string &rName);	// ".nex", lower case; "" without a dot
bool RMBrowseWild (const char *pPattern, const char *pText);	// '*' any characters, in any case

class CRMBrowseIgnore
{
public:
	CRMBrowseIgnore (void);					// the built-in entries
	void AddBuiltIn (const char *pPath);			// an app's own (a card path)
	void Read (const TRMBrowseCard &rCard, const char *const *pFiles);	// the users' files, 0-terminated: "ignore.txt"
	bool Ignored (const std::string &rDir, const std::string &rName) const;
	int BuiltIn (void) const	{ return (int) m_BuiltIn.size (); }
	int User (void) const		{ return (int) m_User.size (); }

private:
	std::vector<std::string> m_BuiltIn, m_User;
};

struct TRMBrowseRow
{
	std::string		Name;		// ".." for the folder above
	bool			bDir;
	unsigned long long	nBytes;
	int			nSaves;		// its states beside it
	bool			bBattery;	// its <name>.sav beside it
};

class CRMBrowseList
{
public:
	explicit CRMBrowseList (const char *const *pExts);	// 0-terminated

	bool Shown (const std::string &rName) const;		// a file of the list's types
	// The folder Dir read again: the selection on rSelect's name, else the first row
	void Read (const TRMBrowseCard &rCard, const CRMBrowseIgnore &rIgnore, const std::string &rSelect = std::string ());
	// Enter on the selection: a folder (or "..") opened, "" returned; a file's card path returned
	std::string Enter (const TRMBrowseCard &rCard, const CRMBrowseIgnore &rIgnore);
	void Up (const TRMBrowseCard &rCard, const CRMBrowseIgnore &rIgnore);	// the folder above, the one left selected
	std::string Selected (void) const;			// the selection's card path ("" none; ".." its folder above)

	std::string		Dir;
	std::vector<TRMBrowseRow> Rows;
	int			nSel = 0, nTop = 0;
	bool			bRead = false;
	bool			bReadable = true;		// the last Read could list the folder
	std::string		StateExt = ".st";		// its states' extension without the slot (METALDRIVE's ".ds")

private:
	std::vector<std::string> m_Exts;
};

#endif
