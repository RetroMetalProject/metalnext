// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// NextZXOS's download on the Pi (nxget.h): rmhttps over rmnet's network (cable or Wi-Fi), the card through FatFs
// (rmfiles mounted it), the progress screen and Esc (emu_platform), Circle's log. Blocking, as the card image maker is:
// the network and USB run in their own tasks meanwhile. The zip and the folder are made as ".part" and renamed only
// whole, so a cut or a cancel never leaves what looks like System/Next's files; the next try removes them.
#include "nxget.h"
#include "emu_platform.h"
#include "rmfatfs.h"
#include "rmhttps.h"
#include "rmnet.h"
#include "rmunzip.h"
#include <circle/logger.h>
#include <circle/timer.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <string.h>
#include <vector>

static const char From[] = "nxget";

static unsigned Ms (void)			{ return (unsigned) (CTimer::GetClockTicks64 () / 1000); }
static std::string Full (const std::string &rPath)	{ return "SD:/" + rPath; }

static bool Exists (const std::string &rPath)
{
	FILINFO Info;
	return f_stat (Full (rPath).c_str (), &Info) == FR_OK;
}

static bool IsFolder (const std::string &rPath)
{
	FILINFO Info;
	return f_stat (Full (rPath).c_str (), &Info) == FR_OK && (Info.fattrib & AM_DIR) != 0;
}

static void RemoveTree (const std::string &rPath)	// a file, or a folder with all it holds
{
	if (IsFolder (rPath))
	{
		std::vector<std::string> Names;
		FATFS_DIR Dir;
		FILINFO Info;
		if (f_opendir (&Dir, Full (rPath).c_str ()) == FR_OK)
		{
			while (f_readdir (&Dir, &Info) == FR_OK && Info.fname[0] != '\0')
			{
				Names.push_back (Info.fname);
			}
			f_closedir (&Dir);
		}
		for (const std::string &rName : Names)
		{
			RemoveTree (rPath + "/" + rName);
		}
	}
	f_unlink (Full (rPath).c_str ());
}

static std::string MB (unsigned long long nBytes)	// "12.3"
{
	char Text[24];
	snprintf (Text, sizeof Text, "%llu.%llu", nBytes >> 20, ((nBytes & 0xFFFFF) * 10) >> 20);
	return Text;
}

static void Show (const char *pHeading, const char *pStep, const char *pDetail, int nPercent)
{
	const emu_progress_t Progress = {pHeading, NX_GET_ZIP " from " NX_GET_HOST, pStep, pDetail, "ESC to stop",
					 nPercent};
	emu_progress (&Progress);
}

// ---- the download: each piece hashed and written, the screen every 200 ms, Esc looked at each time
struct TDownload
{
	FIL			File;
	mbedtls_sha256_context	SHA;
	unsigned long long	nBytes;
	unsigned		nShown;		// when the screen was last drawn, in ms
	bool			bWritten;
	bool			bStopped;	// Esc
};

static boolean Sink (const u8 *pData, unsigned nLength, void *pParam)
{
	TDownload *p = static_cast<TDownload *> (pParam);
	mbedtls_sha256_update (&p->SHA, pData, nLength);
	UINT nDone;
	if (f_write (&p->File, pData, nLength, &nDone) != FR_OK || nDone != nLength)
	{
		p->bWritten = false;
		return FALSE;
	}
	p->nBytes += nLength;
	if (p->nBytes > NX_GET_SIZE)			// longer than the pinned file: not that file
	{
		return FALSE;
	}
	if (Ms () - p->nShown >= 200)
	{
		p->nShown = Ms ();
		char Step[64];
		snprintf (Step, sizeof Step, "DOWNLOADING  %s of %s MB", MB (p->nBytes).c_str (), MB (NX_GET_SIZE).c_str ());
		Show ("DOWNLOADING NEXTZXOS", Step, "then unpacking it, then the card image", (int) (p->nBytes * 100 / NX_GET_SIZE));
	}
	if (emu_progress_cancel ())
	{
		p->bStopped = true;
		return FALSE;
	}
	return TRUE;
}

// ---- the unpacking: rmunzip's progress, the screen every 200 ms
static boolean Unpacking (unsigned nFiles, u64 nBytes, void *pParam)
{
	unsigned *pShown = static_cast<unsigned *> (pParam);
	if (Ms () - *pShown >= 200)
	{
		*pShown = Ms ();
		char Step[64];
		snprintf (Step, sizeof Step, "UNPACKING  %u of %u files", nFiles, NX_GET_FILES);
		Show ("UNPACKING NEXTZXOS", Step, "each file checked; then the card image", (int) (nBytes * 100 / NX_GET_UNPACKED));
	}
	return emu_progress_cancel () ? FALSE : TRUE;
}

static void Prepare (void)				// NEXTZXOS opens at METALNEXT: made if the card has none
{
	f_mkdir (Full ("METALNEXT").c_str ());
}

static bool Online (void)
{
	CRMNet *pNet = CRMNet::Get ();
	return pNet != 0 && pNet->IsRunning ();
}

static bool Get (std::string &rWhy)
{
	const std::string Part = "METALNEXT/" NX_GET_ZIP ".part", Folder = NX_GET_FOLDER, FolderPart = Folder + ".part";
	if (!Online ())
	{
		rWhy = "no network: plug in a cable, or JOIN a Wi-Fi network in NETWORK";
		return false;
	}
	if (Exists (Folder))
	{
		rWhy = "SD:/" + Folder + " is there already";
		return false;
	}
	RemoveTree (Part);				// what a cut or cancelled try left
	RemoveTree (FolderPart);
	FATFS *pFS;
	DWORD nClusters;
	if (f_getfree ("SD:", &nClusters, &pFS) == FR_OK)
	{
		const unsigned long long nFree = (unsigned long long) nClusters * pFS->csize * 512;
		if (nFree < NX_GET_SIZE + NX_GET_UNPACKED + (16ull << 20))
		{
			rWhy = "the card needs " + MB (NX_GET_SIZE + NX_GET_UNPACKED + (16ull << 20)) + " MB free";
			return false;
		}
	}

	f_mkdir (Full ("METALNEXT").c_str ());		// a new card has none yet; already there: no harm
	Show ("DOWNLOADING NEXTZXOS", "CONNECTING", "then unpacking it, then the card image", 0);
	TDownload Download;
	memset (&Download, 0, sizeof Download);
	Download.bWritten = true;
	if (f_open (&Download.File, Full (Part).c_str (), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
	{
		rWhy = "cannot write SD:/METALNEXT";
		return false;
	}
	mbedtls_sha256_init (&Download.SHA);
	mbedtls_sha256_starts (&Download.SHA, 0);
	const unsigned nStart = Ms ();
	CRMHTTPS HTTPS (CRMNet::Get ()->GetNet ());
	HTTPS.LoadBuiltinRoots ();
	HTTPS.SetTimeout (30);
	const boolean bGot = HTTPS.Get (NX_GET_URL, Sink, &Download);
	const bool bClosed = f_close (&Download.File) == FR_OK;
	u8 Digest[32];
	mbedtls_sha256_finish (&Download.SHA, Digest);
	mbedtls_sha256_free (&Download.SHA);
	char Hex[65];
	for (unsigned i = 0; i < 32; i++)
	{
		snprintf (Hex + 2 * i, 3, "%02x", Digest[i]);
	}
	CLogger::Get ()->Write (From, LogNotice, "download %s: %llu bytes in %u ms, step %s, sha256 %.16s", bGot ? "ok" : "failed",
				Download.nBytes, Ms () - nStart, HTTPS.GetStep (), Hex);
	if (Download.bStopped || !bGot || !Download.bWritten || !bClosed || Download.nBytes != NX_GET_SIZE
	    || strcmp (Hex, NX_GET_SHA256) != 0)
	{
		RemoveTree (Part);
		rWhy = Download.bStopped ? "cancelled"
		       : !Download.bWritten || !bClosed ? "cannot write the card"
		       : !bGot ? std::string ("the download failed (") + HTTPS.GetStep () + ")"
		       : "the file from specnext.com isn't the one MetalNext knows";
		return false;
	}

	unsigned nShown = 0;
	Show ("UNPACKING NEXTZXOS", "UNPACKING", "each file checked; then the card image", 0);
	CString Report;
	const boolean bUnzipped = RMUnzip (Part.c_str (), "", FolderPart.c_str (), &Report, Unpacking, &nShown);
	RemoveTree (Part);				// the zip goes either way (the folder kept)
	CLogger::Get ()->Write (From, LogNotice, "unzip: %s", (const char *) Report);
	if (!bUnzipped)
	{
		RemoveTree (FolderPart);
		rWhy = strstr (Report, "cancelled") != 0 ? "cancelled" : "unpacking failed";
		return false;
	}
	if (f_rename (Full (FolderPart).c_str (), Full (Folder).c_str ()) != FR_OK)
	{
		rWhy = "cannot rename SD:/" + FolderPart;
		return false;
	}
	return true;
}

// Registered as the kernel starts: nxui.cpp's s_Getter is a plain static, set before any constructor could clear it
static struct TGetInit
{
	TGetInit (void)		{ NxUISetGetter ({Get, Online, Prepare}); }
} s_GetInit;
