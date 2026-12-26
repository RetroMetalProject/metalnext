// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext's card images (nxmake.h; their sizes and resizing).
// Through FatFs only: the Pi (nxmake_pi.cpp) and the PC's test (host/nxmaketest.cpp) run it.
//
// Making one from a folder of System/Next's files (sn-nosrc or sn-lite, unzipped on the card): METALNEXT/nextzxos.img
// 1. METALNEXT/nextzxos.tmp made as long as asked, 512 MB to 4 GB (FatFs's seek past the end allocates the clusters
//    without writing them), so the old image stays until the new one is whole;
// 2. a FAT32 volume written into it (rmfat32: 8 KB clusters from 1 GB, about 131,000 a GB; 4 KB at 512 MB, where 8 KB
//    would make a FAT16's count: SpecNext's emulator image has 32,758, which the Next's firmware takes for FAT16);
// 3. the image mounted as slot 0's volume (SD2:, which FILES' File Commander shares) and the folder copied in, the
//    files' dates and attributes kept, a notice meanwhile (emu_progress); Esc (a pad's B) cancels;
// 4. machines/next/config.ini written with MetalNext's settings (the factory one, timing=8, stops at the firmware's
//    video test, which means nothing on the Pi);
// 5. the old image removed and the new one renamed in its place.
//
// Resizing one: a new image made as in 1 and 2, the old one mounted as slot 1's volume (FD:) and its files copied
// in (Esc cancels: the new one deleted); the new one mounted again, so it is read from the card, and compared with the
// old one file by file (Esc skips that; a difference: the new one deleted); then the old one renamed <name>-old.img
// and the new one put in its place. The screens then offer to delete the old one (Remove).
#include "nxmake.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "rmfat32.h"
#include "rmfatfs.h"

#define CHUNK		(64 * 1024)
#define COMBINE		RMIMAGE_MAX_TRANSFER		// sectors: the image's writes gathered into 512 KB (sdhost's most)
#define MARGIN		(16ull << 20)			// the card's bytes kept free beyond a new image

static TNxMakeHost s_Host;
static uint8_t s_Buffer[CHUNK], s_Other[CHUNK];

// The settings of today's working image (jnext's fix-sdcard-image.sh's): the video timing set, Mega Drive joysticks
static const char s_ConfigIni[] =
	"scandoubler=1\n50_60hz=0\ntimex=1\npsgmode=0\nstereomode=1\nintsnd=1\nturbosound=1\ndac=1\ndivmmc=0\ndivports=1\n"
	"mf=0\njoystick1=2\njoystick2=0\nps2=0\nscanlines=0\nturbokey=1\ntiming=0\ndefault=0\ndma=0\nkeyb_issue=0\nay48=0\n"
	"uart_i2c=1\nkmouse=1\nulaplus=1\nhdmisound=1\nbeepmode=0\nbuttonswap=0\nmousedpi=1\n";

static void Log (const char *pFormat, ...)
{
	if (s_Host.Log == 0) return;
	char Line[300];
	va_list Args;
	va_start (Args, pFormat);
	vsnprintf (Line, sizeof Line, pFormat, Args);
	va_end (Args);
	s_Host.Log (Line);
}

static unsigned Ms (void)	{ return s_Host.Ms != 0 ? s_Host.Ms () : 0; }

// A FatFs path: a root ("SD:/METALNEXT/sn-lite", "FD:") and a path under it ("" or "/machines/next")
static std::string Path (const std::string &rRoot, const std::string &rRel)
{
	if (!rRel.empty ()) return rRoot + rRel;
	return !rRoot.empty () && rRoot.back () == ':' ? rRoot + "/" : rRoot;
}

// A tree's files and bytes, and the bytes a new image needs for them: each file in whole 8 KB clusters (the most a new
// image's are), each folder 16 KB
struct TCount
{
	unsigned		nFiles;
	unsigned long long	nBytes, nNeeds;
};

static bool Count (const std::string &rRoot, const std::string &rRel, TCount &rC)
{
	FATFS_DIR Dir;
	if (f_opendir (&Dir, Path (rRoot, rRel).c_str ()) != FR_OK) return false;
	FILINFO Info;
	bool bOK = true;
	while (bOK && f_readdir (&Dir, &Info) == FR_OK && Info.fname[0] != '\0')
	{
		if (Info.fattrib & AM_DIR)
		{
			rC.nNeeds += 16 << 10;
			bOK = Count (rRoot, rRel + "/" + Info.fname, rC);
		}
		else
		{
			rC.nFiles++;
			rC.nBytes += Info.fsize;
			rC.nNeeds += ((unsigned long long) Info.fsize + 8191) & ~8191ull;
		}
	}
	f_closedir (&Dir);
	return bOK;
}

// ---- the notice (emu_progress) and Esc
struct TJob
{
	const char		*pHeading, *pFooter, *pDone;	// pDone: "copied", "verified"
	std::string		Line;
	unsigned		nFiles, nDone;
	unsigned long long	nBytes, nDoneBytes;
	int			nShown;
	bool			bCancel;
};

static void Show (TJob &rJ, const char *pStep, bool bForce)
{
	const int nPercent = rJ.nBytes != 0 ? (int) (rJ.nDoneBytes * 100 / rJ.nBytes) : 0;
	if (!bForce && nPercent == rJ.nShown) return;
	rJ.nShown = nPercent;
	char Detail[80];
	snprintf (Detail, sizeof Detail, "%s %u of %u files, %d %%", rJ.pDone, rJ.nDone, rJ.nFiles, nPercent);
	const emu_progress_t P = {rJ.pHeading, rJ.Line.c_str (), pStep, Detail, rJ.pFooter, nPercent};
	if (s_Host.Show != 0) s_Host.Show (&P);
}

static bool Cancelled (TJob &rJ)
{
	if (!rJ.bCancel && s_Host.Cancel != 0 && s_Host.Cancel ()) rJ.bCancel = true;
	return rJ.bCancel;
}

// ---- copying and comparing two trees
static void Stamp (const std::string &rTo, const FILINFO &rFrom)	// the original's date and attributes (f_close
{									// stamps a file with the time now)
	FILINFO T;
	memset (&T, 0, sizeof T);
	T.fdate = rFrom.fdate;
	T.ftime = rFrom.ftime;
	f_utime (rTo.c_str (), &T);
	const BYTE nMask = AM_RDO | AM_HID | AM_SYS | AM_ARC;
	f_chmod (rTo.c_str (), rFrom.fattrib & nMask, nMask);
}

static bool CopyTree (TJob &rJ, const std::string &rFrom, const std::string &rTo, const std::string &rRel, std::string &rWhy)
{
	FATFS_DIR Dir;
	if (f_opendir (&Dir, Path (rFrom, rRel).c_str ()) != FR_OK)
	{
		rWhy = "cannot read " + Path (rFrom, rRel);
		return false;
	}
	FILINFO Info;
	bool bOK = true;
	while (bOK && f_readdir (&Dir, &Info) == FR_OK && Info.fname[0] != '\0')
	{
		const std::string Rel = rRel + "/" + Info.fname, To = rTo + Rel;
		if (Info.fattrib & AM_DIR)
		{
			const FRESULT r = f_mkdir (To.c_str ());
			if (r != FR_OK && r != FR_EXIST) { rWhy = "cannot make " + Rel; bOK = false; break; }
			bOK = CopyTree (rJ, rFrom, rTo, Rel, rWhy);
			if (bOK) Stamp (To, Info);
			continue;
		}
		FIL In, Out;
		if (f_open (&In, (rFrom + Rel).c_str (), FA_READ) != FR_OK)
		{
			rWhy = "cannot read " + Rel;
			bOK = false;
			break;
		}
		if (f_open (&Out, To.c_str (), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
		{
			f_close (&In);
			rWhy = "cannot write " + Rel + " into the image";
			bOK = false;
			break;
		}
		Show (rJ, Rel.c_str () + 1, rJ.nDone % 16 == 0);
		for (;;)
		{
			if (Cancelled (rJ)) { rWhy = "cancelled"; bOK = false; break; }
			UINT nRead = 0, nWritten = 0;
			if (f_read (&In, s_Buffer, CHUNK, &nRead) != FR_OK) { rWhy = "a read failed: " + Rel; bOK = false; break; }
			if (nRead == 0) break;
			if (f_write (&Out, s_Buffer, nRead, &nWritten) != FR_OK || nWritten != nRead)
			{
				rWhy = "the image is full: " + Rel;
				bOK = false;
				break;
			}
			rJ.nDoneBytes += nRead;
			Show (rJ, Rel.c_str () + 1, false);
		}
		f_close (&In);
		if (f_close (&Out) != FR_OK && bOK) { rWhy = "cannot write " + Rel + " into the image"; bOK = false; }
		if (bOK) Stamp (To, Info);
		rJ.nDone++;
	}
	f_closedir (&Dir);
	return bOK;
}

// The new tree against the old one: each file's size and bytes, each folder there. Esc stops it, true (bCancel set)
static bool CheckTree (TJob &rJ, const std::string &rOld, const std::string &rNew, const std::string &rRel, std::string &rWhy)
{
	FATFS_DIR Dir;
	if (f_opendir (&Dir, Path (rOld, rRel).c_str ()) != FR_OK)
	{
		rWhy = "cannot read " + Path (rOld, rRel);
		return false;
	}
	FILINFO Info, New;
	bool bOK = true;
	while (bOK && !rJ.bCancel && f_readdir (&Dir, &Info) == FR_OK && Info.fname[0] != '\0')
	{
		const std::string Rel = rRel + "/" + Info.fname;
		if (f_stat ((rNew + Rel).c_str (), &New) != FR_OK || (New.fattrib & AM_DIR) != (Info.fattrib & AM_DIR)
		    || New.fsize != Info.fsize)
		{
			rWhy = "verification failed: " + Rel.substr (1) + " differs";
			bOK = false;
			break;
		}
		if (Info.fattrib & AM_DIR)
		{
			bOK = CheckTree (rJ, rOld, rNew, Rel, rWhy);
			continue;
		}
		FIL A, B;
		if (f_open (&A, (rOld + Rel).c_str (), FA_READ) != FR_OK)
		{
			rWhy = "cannot read " + Rel.substr (1);
			bOK = false;
			break;
		}
		if (f_open (&B, (rNew + Rel).c_str (), FA_READ) != FR_OK)
		{
			f_close (&A);
			rWhy = "cannot read the copy of " + Rel.substr (1);
			bOK = false;
			break;
		}
		Show (rJ, Rel.c_str () + 1, rJ.nDone % 16 == 0);
		while (!Cancelled (rJ))
		{
			UINT nA = 0, nB = 0;
			if (f_read (&A, s_Buffer, CHUNK, &nA) != FR_OK || f_read (&B, s_Other, CHUNK, &nB) != FR_OK)
			{
				rWhy = "a read failed: " + Rel.substr (1);
				bOK = false;
				break;
			}
			if (nA != nB || memcmp (s_Buffer, s_Other, nA) != 0)
			{
				rWhy = "verification failed: " + Rel.substr (1) + " differs";
				bOK = false;
				break;
			}
			if (nA == 0) break;
			rJ.nDoneBytes += nA;
			Show (rJ, Rel.c_str () + 1, false);
		}
		f_close (&A);
		f_close (&B);
		rJ.nDone++;
	}
	f_closedir (&Dir);
	return bOK;
}

// ---- a new image: the file, its FAT32 volume, mounted as slot 0's volume with its writes gathered
static bool Write (void *pCtx, uint64_t nSector, const void *pBuffer, unsigned nCount)
{
	return ((CRMImage *) pCtx)->Write (nSector, pBuffer, nCount);
}

static bool Room (unsigned long long nBytes, std::string &rWhy)
{
	DWORD nFree = 0;
	FATFS *pFs = 0;
	if (f_getfree ("SD:", &nFree, &pFs) != FR_OK || (unsigned long long) nFree * pFs->csize * 512 < nBytes + MARGIN)
	{
		rWhy = "the card needs " + NxSize (nBytes) + " free";
		return false;
	}
	return true;
}

static bool NewImage (TJob &rJ, const std::string &rTmp, unsigned long long nBytes, std::string &rWhy)
{
	f_unlink (rTmp.c_str ());
	Show (rJ, ("MAKING ROOM: " + NxSize (nBytes)).c_str (), true);
	FIL File;
	if (f_open (&File, rTmp.c_str (), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
	{
		rWhy = "cannot make " + rTmp;
		return false;
	}
	const bool bLong = f_lseek (&File, (FSIZE_t) nBytes) == FR_OK && f_tell (&File) == nBytes;
	if (f_close (&File) != FR_OK || !bLong)
	{
		f_unlink (rTmp.c_str ());
		rWhy = "no room for " + NxSize (nBytes) + " on the card";
		return false;
	}
	Show (rJ, "FORMATTING", true);
	CRMImage &rImage = *s_Host.Slot (0);
	char Why[80] = "";
	rImage.CombineWrites (COMBINE);			// 512 KB writes, not FatFs's 8 KB (0.6 MB/s)
	bool bOK = rImage.Open (rTmp.c_str (), Why, sizeof Why) && rm_fat32_make (rImage.GetSectors (), Write, &rImage, Why, sizeof Why);
	rImage.Close ();
	bOK = bOK && rImage.Mount (rTmp.c_str (), s_Host.Volume[0], Why, sizeof Why);
	if (!bOK)
	{
		rImage.CombineWrites (0);
		f_unlink (rTmp.c_str ());
		rWhy = Why;
	}
	return bOK;
}

static bool SizeOK (unsigned long long nBytes, std::string &rWhy)
{
	if (nBytes >= NX_IMAGE_STEP && nBytes <= NX_IMAGE_MAX) return true;
	rWhy = "not a size for an image: " + NxSize (nBytes);
	return false;
}

// ---- making one from System/Next's files
static bool MakeIt (const std::string &rFrom, const std::string &rTo, unsigned long long nBytes, std::string &rWhy)
{
	TJob J = {"MAKING THE CARD IMAGE", "ESC to cancel", "copied", "SD:/" + rFrom + "/  to  SD:/" + rTo + ", " + NxSize (nBytes),
		  0, 0, 0, 0, -1, false};
	if (!SizeOK (nBytes, rWhy)) return false;
	Show (J, "COUNTING THE FILES", true);
	TCount C = {0, 0, 0};
	if (!Count ("SD:/" + rFrom, "", C))
	{
		rWhy = "cannot read SD:/" + rFrom;
		return false;
	}
	J.nFiles = C.nFiles;
	J.nBytes = C.nBytes;
	if (!Room (nBytes, rWhy)) return false;
	const std::string Tmp = "SD:/" + rTo.substr (0, rTo.rfind ('.')) + ".tmp", Vol = s_Host.Volume[0];
	if (!NewImage (J, Tmp, nBytes, rWhy)) return false;
	bool bOK = CopyTree (J, "SD:/" + rFrom, Vol, "", rWhy);
	if (bOK)
	{
		Show (J, "machines/next/config.ini", true);
		f_mkdir ((Vol + "/machines").c_str ());
		f_mkdir ((Vol + "/machines/next").c_str ());
		FIL File;
		UINT nWritten = 0;
		bOK = f_open (&File, (Vol + "/machines/next/config.ini").c_str (), FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
		bOK = bOK && f_write (&File, s_ConfigIni, sizeof s_ConfigIni - 1, &nWritten) == FR_OK && nWritten == sizeof s_ConfigIni - 1;
		bOK = f_close (&File) == FR_OK && bOK;
		if (!bOK) rWhy = "cannot write config.ini";
	}
	CRMImage &rImage = *s_Host.Slot (0);
	rImage.Unmount ();				// the gathered writes flushed
	rImage.CombineWrites (0);
	if (!bOK)
	{
		f_unlink (Tmp.c_str ());
		return false;
	}
	f_unlink (("SD:/" + rTo).c_str ());		// in the old one's place
	if (f_rename (Tmp.c_str (), ("SD:/" + rTo).c_str ()) != FR_OK)
	{
		rWhy = "made as " + Tmp + ", but not renamed";
		return false;
	}
	return true;
}

static bool Make (const std::string &rFrom, const std::string &rTo, unsigned long long nBytes, std::string &rWhy)
{
	const unsigned nStart = Ms ();
	const bool bOK = MakeIt (rFrom, rTo, nBytes, rWhy);
	Log ("%s %s (%s) from %s in %u ms%s%s", bOK ? "made" : "not made", rTo.c_str (), NxSize (nBytes).c_str (), rFrom.c_str (),
	     Ms () - nStart, bOK ? "" : ": ", bOK ? "" : rWhy.c_str ());
	return bOK;
}

// ---- an image: its size and files (slot 1, mounted meanwhile)
static bool Image (const std::string &rPath, unsigned long long &rSize, unsigned &rFiles, unsigned long long &rBytes,
		   unsigned long long &rNeeds)
{
	FILINFO Info;
	if (f_stat (("SD:/" + rPath).c_str (), &Info) != FR_OK) return false;
	rSize = Info.fsize;
	CRMImage &rImage = *s_Host.Slot (1);
	char Why[80];
	if (!rImage.Mount (("SD:/" + rPath).c_str (), s_Host.Volume[1], Why, sizeof Why)) return false;
	TCount C = {0, 0, 0};
	const bool bOK = Count (s_Host.Volume[1], "", C);
	rImage.Unmount ();
	rFiles = C.nFiles;
	rBytes = C.nBytes;
	rNeeds = C.nNeeds;
	return bOK;
}

// ---- resizing one: copied into a new image, verified, the old one kept beside it
static TNxResize ResizeIt (const std::string &rPath, unsigned long long nBytes, std::string &rOld, std::string &rWhy)
{
	const std::string Card = "SD:/" + rPath, Base = rPath.substr (0, rPath.rfind ('.')), Tmp = "SD:/" + Base + ".tmp";
	const std::string From = s_Host.Volume[1], To = s_Host.Volume[0];
	TJob J = {"RESIZING THE CARD IMAGE", "ESC to cancel", "copied", Card + "  to  " + NxSize (nBytes), 0, 0, 0, 0, -1, false};
	if (!SizeOK (nBytes, rWhy)) return NxResizeFailed;
	Show (J, "READING THE IMAGE", true);
	CRMImage &rOldImage = *s_Host.Slot (1), &rNew = *s_Host.Slot (0);
	char Why[80] = "";
	if (!rOldImage.Mount (Card.c_str (), From.c_str (), Why, sizeof Why))
	{
		rWhy = std::string ("cannot read it: ") + Why;
		return NxResizeFailed;
	}
	TCount C = {0, 0, 0};
	bool bOK = Count (From, "", C);
	if (!bOK) rWhy = "cannot read its files";
	else if (C.nNeeds > nBytes / 100 * 98)		// the FATs and the folders' entries in the rest
	{
		rWhy = "its files need more than " + NxSize (nBytes);
		bOK = false;
	}
	J.nFiles = C.nFiles;
	J.nBytes = C.nBytes;
	bOK = bOK && Room (nBytes, rWhy) && NewImage (J, Tmp, nBytes, rWhy);
	if (!bOK)
	{
		rOldImage.Unmount ();
		return NxResizeFailed;
	}
	bOK = CopyTree (J, From, To, "", rWhy);
	rNew.Unmount ();				// the gathered writes flushed: verification reads the card
	rNew.CombineWrites (0);
	const bool bCancelled = J.bCancel;
	bool bChecked = false;
	if (bOK)
	{
		J.pFooter = "ESC to skip verification";
		J.pDone = "verified";
		J.nDone = 0;
		J.nDoneBytes = 0;
		J.nShown = -1;
		J.bCancel = false;
		Show (J, "VERIFYING THE COPY", true);
		bOK = rNew.Mount (Tmp.c_str (), To.c_str (), Why, sizeof Why);
		if (!bOK) rWhy = std::string ("cannot read the copy: ") + Why;
		else
		{
			bOK = CheckTree (J, From, To, "", rWhy);
			bChecked = bOK && !J.bCancel;
			rNew.Unmount ();
		}
	}
	rOldImage.Unmount ();
	if (!bOK)
	{
		f_unlink (Tmp.c_str ());
		return bCancelled ? NxResizeCancelled : NxResizeFailed;
	}

	// the new one in the old one's place, the old one beside it
	FILINFO Info;
	rOld = Base + "-old.img";
	for (int n = 2; f_stat (("SD:/" + rOld).c_str (), &Info) == FR_OK; n++) rOld = Base + "-old" + std::to_string (n) + ".img";
	if (f_rename (Card.c_str (), ("SD:/" + rOld).c_str ()) != FR_OK)
	{
		f_unlink (Tmp.c_str ());
		rWhy = "cannot rename it to " + rOld;
		return NxResizeFailed;
	}
	if (f_rename (Tmp.c_str (), Card.c_str ()) != FR_OK)
	{
		f_rename (("SD:/" + rOld).c_str (), Card.c_str ());
		f_unlink (Tmp.c_str ());
		rWhy = "cannot put the new one in its place";
		return NxResizeFailed;
	}
	return bChecked ? NxResizeVerified : NxResizeUnverified;
}

static TNxResize Resize (const std::string &rPath, unsigned long long nBytes, std::string &rOld, std::string &rWhy)
{
	static const char *const Said[] = {"not resized", "cancelled", "resized, verified", "resized, verification skipped"};
	const unsigned nStart = Ms ();
	const TNxResize Result = ResizeIt (rPath, nBytes, rOld, rWhy);
	Log ("%s to %s: %s in %u ms%s%s", rPath.c_str (), NxSize (nBytes).c_str (), Said[Result], Ms () - nStart,
	     Result == NxResizeFailed ? ": " : "", Result == NxResizeFailed ? rWhy.c_str () : "");
	return Result;
}

static bool Remove (const std::string &rPath)
{
	const bool bOK = f_unlink (("SD:/" + rPath).c_str ()) == FR_OK;
	Log ("%s %s", bOK ? "deleted" : "cannot delete", rPath.c_str ());
	return bOK;
}

// ---- System/Next's files, the card's free bytes
static bool SystemFiles (const std::string &rDir)
{
	FILINFO Info;
	return f_stat (("SD:/" + rDir + "/TBBLUE.FW").c_str (), &Info) == FR_OK
	       && f_stat (("SD:/" + rDir + "/machines/next").c_str (), &Info) == FR_OK && (Info.fattrib & AM_DIR);
}

static unsigned long long Free (void)
{
	DWORD nFree = 0;
	FATFS *pFs = 0;
	return f_getfree ("SD:", &nFree, &pFs) == FR_OK ? (unsigned long long) nFree * pFs->csize * 512 : 0;
}

static bool CountFiles (const std::string &rDir, unsigned &rFiles, unsigned long long &rBytes)
{
	TCount C = {0, 0, 0};
	const bool bOK = Count ("SD:/" + rDir, "", C);
	rFiles = C.nFiles;
	rBytes = C.nBytes;
	return bOK;
}

const TNxMaker &NxMaker (void)
{
	static const TNxMaker Maker = {SystemFiles, CountFiles, Free, Make, Image, Resize, Remove};
	return Maker;
}

void NxMakeSetHost (const TNxMakeHost &rHost)
{
	s_Host = rHost;
	NxUISetMaker (NxMaker ());
}
