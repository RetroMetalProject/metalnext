// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// RaspMetal: every machine's outer screen's card on the Pi (emu_outer.h; MetalNext's nxui_card.cpp
// made general): a folder read with FatFs in one pass (a stat for each entry would search the folder again each time:
// hundreds of games in one folder); hidden and system entries left out; card paths opened as they are.
#include "emu_outer.h"
#include "rmfatfs.h"

static bool List (const std::string &rDir, std::vector<TRMBrowseEntry> &rOut)
{
	FATFS_DIR Dir;
	const std::string Path = "SD:/" + rDir;
	if (f_opendir (&Dir, Path.c_str ()) != FR_OK)
	{
		return false;
	}
	FILINFO Info;
	while (f_readdir (&Dir, &Info) == FR_OK && Info.fname[0] != '\0')
	{
		if (Info.fattrib & (AM_HID | AM_SYS))
		{
			continue;
		}
		rOut.push_back ({Info.fname, (Info.fattrib & AM_DIR) != 0, (unsigned long long) Info.fsize});
	}
	f_closedir (&Dir);
	return true;
}

static std::string Host (const std::string &rPath)
{
	return rPath;
}

static struct TCardInit
{
	TCardInit (void)	{ EmuOuterSetCard ({List, Host}); }
} s_CardInit;
