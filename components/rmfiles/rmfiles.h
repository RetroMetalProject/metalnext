// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmfiles: files on the SD card over the host link, after
// the ESP32-P4 version's `sd put`. Commands: df, ls, stat, mkdir, rm, put + w (upload), get (download).
//
// Paths are relative to the card's root, percent-encoded (%20 for a space), with no ".." parts.
// Uploads go to <path>.part, are read back and CRC-32-checked when complete, and only then renamed.
// Protected, in the root: the firmware files and the device trees (*.dtb) can never be written or
// removed; config.txt, cmdline.txt, the kernels, the armstub and raspmetal.txt can be overwritten only
// with `put ... force`, and never removed; wpa_supplicant.conf (the Wi-Fi keys) is never read either.
#ifndef RM_RMFILES_H
#define RM_RMFILES_H

#include <circle/interrupt.h>
#include <circle/string.h>
#include <circle/timer.h>
#include <circle/types.h>
#include <SDCard/emmc.h>
#include "rmfatfs.h"

#include "rmlink.h"

#define RMFILES_CHUNK_MAX	2048	// bytes per `w` or `get`: one multi-block SD write
#define RMFILES_PATH_MAX	256

class CRMFiles
{
public:
	CRMFiles (CInterruptSystem *pInterrupt, CTimer *pTimer);
	~CRMFiles (void);

	boolean Initialize (void);		// the SD card and its FAT file system
	void Register (CRMLink *pLink);

	// A path from the card's root: 0 an ordinary file; 1 a firmware file (never written or removed);
	// 2 a boot file (written only with force, never removed); 3 wpa_supplicant.conf, the Wi-Fi keys
	// (never read, written only with force, never removed)
	static unsigned Protection (const char *pRelative);

	boolean IsMounted (void) const		{ return m_bMounted; }

private:
	static boolean CmdDf (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdLs (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdStat (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdMkdir (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdRm (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdMv (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdPut (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdW (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdGet (int argc, char **argv, CString *pReply, void *pParam);

	void AbortPut (void);
	void CloseGet (void);
	boolean FinishPut (CString *pReply);

private:
	CEMMCDevice	m_EMMC;
	FATFS		m_FileSystem;
	boolean		m_bMounted;

	// the upload in progress, if any
	boolean		m_bPutOpen;
	FIL		m_PutFile;
	char		m_PutPath[RMFILES_PATH_MAX];	// "SD:/<path>"
	char		m_PartPath[RMFILES_PATH_MAX];	// "SD:/<path>.part"
	u32		m_nPutSize;
	u32		m_nPutCRC;
	u32		m_nPutPos;

	// the file `get` read last, kept open so that a sequential download doesn't seek from the start
	boolean		m_bGetOpen;
	FIL		m_GetFile;
	char		m_GetPath[RMFILES_PATH_MAX];
};

#endif
