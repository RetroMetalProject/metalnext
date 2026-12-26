// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmunzip: extracts a zip archive on the card into a folder of the card. See rmunzip.h.
//
// The archive's central directory (at its end) gives each entry's method, sizes, CRC-32 and the offset of its local
// header; the data follows that header. Deflated data goes through tinfl into a 32 KB circular window, written out as
// it fills.
#include "rmunzip.h"

#include "rmfatfs.h"
#include "tinfl.h"

#include <circle/timer.h>
#include <stdlib.h>
#include <string.h>

#include <string>

static const char Drive[] = "SD:/";
static const unsigned InSize = 16 * 1024;
static const size_t CentralMax = 1024 * 1024;		// a catalog's zips hold a few dozen entries

static u32 s_CRCTable[256];

static u32 CRC32 (u32 nCRC, const u8 *pData, size_t nLength)
{
	if (s_CRCTable[1] == 0)
	{
		for (u32 i = 0; i < 256; i++)
		{
			u32 c = i;
			for (unsigned k = 0; k < 8; k++)
			{
				c = c & 1 ? 0xEDB88320 ^ (c >> 1) : c >> 1;
			}
			s_CRCTable[i] = c;
		}
	}
	nCRC = ~nCRC;
	while (nLength-- > 0)
	{
		nCRC = s_CRCTable[(nCRC ^ *pData++) & 0xFF] ^ (nCRC >> 8);
	}
	return ~nCRC;
}

static u32 LE16 (const u8 *p)
{
	return p[0] | (u32) p[1] << 8;
}

static u32 LE32 (const u8 *p)
{
	return p[0] | (u32) p[1] << 8 | (u32) p[2] << 16 | (u32) p[3] << 24;
}

// No "..", "\", ":", leading "/" or empty part
static boolean SafeName (const std::string &rName)
{
	if (   rName.empty () || rName[0] == '/'
	    || rName.find ('\\') != std::string::npos || rName.find (':') != std::string::npos
	    || rName.find ("//") != std::string::npos)
	{
		return FALSE;
	}
	size_t nStart = 0;
	for (;;)
	{
		const size_t nSlash = rName.find ('/', nStart);
		const std::string Part = rName.substr (nStart, nSlash == std::string::npos ? std::string::npos : nSlash - nStart);
		if (Part == ".." || Part == ".")
		{
			return FALSE;
		}
		if (nSlash == std::string::npos)
		{
			return TRUE;
		}
		nStart = nSlash + 1;
	}
}

// Every folder of a full path ("SD:/APPS/x.new/overlays/a.dtbo": APPS, APPS/x.new, APPS/x.new/overlays) made if missing
static boolean MakeParents (const std::string &rFull)
{
	for (size_t nSlash = rFull.find ('/', sizeof Drive - 1); nSlash != std::string::npos;
	     nSlash = rFull.find ('/', nSlash + 1))
	{
		const FRESULT Result = f_mkdir (rFull.substr (0, nSlash).c_str ());
		if (Result != FR_OK && Result != FR_EXIST)
		{
			return FALSE;
		}
	}
	return TRUE;
}

static boolean ReadAt (FIL *pFile, FSIZE_t nOffset, void *pBuffer, UINT nLength)
{
	UINT nRead;
	return    f_lseek (pFile, nOffset) == FR_OK
	       && f_read (pFile, pBuffer, nLength, &nRead) == FR_OK
	       && nRead == nLength;
}

// The caller's progress (RMUnzip's pProgress): told every 512 KB within an entry, and after it
struct TProgress
{
	TRMUnzipProgress	*pFn;
	void			*pParam;
	unsigned		nFiles;		// written whole so far
	u64			nBytes;		// the entries before this one
	u64			nNext;		// the next call within the entry, in its bytes
	boolean			bStopped;
};

static boolean Tell (TProgress *pProgress, u32 nWritten)
{
	if (pProgress == 0 || pProgress->pFn == 0 || nWritten < pProgress->nNext)
	{
		return TRUE;
	}
	pProgress->nNext = nWritten + (512u << 10);
	if (!(*pProgress->pFn) (pProgress->nFiles, pProgress->nBytes + nWritten, pProgress->pParam))
	{
		pProgress->bStopped = TRUE;
		return FALSE;
	}
	return TRUE;
}

// One entry's data (method 0 or 8), from the archive's current position into pOut; its size and CRC-32 returned
static boolean CopyEntry (FIL *pZip, FIL *pOut, unsigned nMethod, u32 nCompressed, u8 *pIn, u8 *pWindow,
			  tinfl_decompressor *pInflate, u32 *pnWritten, u32 *pnCRC, TProgress *pProgress)
{
	u32 nLeft = nCompressed;
	*pnWritten = 0;
	*pnCRC = 0;
	UINT nDone;

	if (nMethod == 0)
	{
		while (nLeft > 0)
		{
			const UINT nChunk = nLeft < InSize ? nLeft : InSize;
			if (   f_read (pZip, pIn, nChunk, &nDone) != FR_OK || nDone != nChunk
			    || f_write (pOut, pIn, nChunk, &nDone) != FR_OK || nDone != nChunk)
			{
				return FALSE;
			}
			*pnCRC = CRC32 (*pnCRC, pIn, nChunk);
			*pnWritten += nChunk;
			nLeft -= nChunk;
			if (!Tell (pProgress, *pnWritten))
			{
				return FALSE;
			}
		}
		return TRUE;
	}

	tinfl_init (pInflate);
	size_t nWindowAt = 0;
	size_t nInAvailable = 0;
	size_t nInAt = 0;
	for (;;)
	{
		if (nInAvailable == 0 && nLeft > 0)
		{
			const UINT nChunk = nLeft < InSize ? nLeft : InSize;
			if (f_read (pZip, pIn, nChunk, &nDone) != FR_OK || nDone != nChunk)
			{
				return FALSE;
			}
			nLeft -= nChunk;
			nInAvailable = nChunk;
			nInAt = 0;
		}
		size_t nInBytes = nInAvailable;
		size_t nOutBytes = TINFL_LZ_DICT_SIZE - nWindowAt;
		const tinfl_status Status = tinfl_decompress (pInflate, pIn + nInAt, &nInBytes, pWindow, pWindow + nWindowAt,
							      &nOutBytes, nLeft > 0 ? TINFL_FLAG_HAS_MORE_INPUT : 0);
		nInAt += nInBytes;
		nInAvailable -= nInBytes;
		if (nOutBytes > 0)
		{
			if (f_write (pOut, pWindow + nWindowAt, nOutBytes, &nDone) != FR_OK || nDone != nOutBytes)
			{
				return FALSE;
			}
			*pnCRC = CRC32 (*pnCRC, pWindow + nWindowAt, nOutBytes);
			*pnWritten += nOutBytes;
			nWindowAt = (nWindowAt + nOutBytes) & (TINFL_LZ_DICT_SIZE - 1);
			if (!Tell (pProgress, *pnWritten))
			{
				return FALSE;
			}
		}
		if (Status == TINFL_STATUS_DONE)
		{
			return TRUE;
		}
		if (   Status < TINFL_STATUS_DONE
		    || (Status == TINFL_STATUS_NEEDS_MORE_INPUT && nInAvailable == 0 && nLeft == 0))
		{
			return FALSE;				// corrupt, or cut short
		}
	}
}

boolean RMUnzip (const char *pZip, const char *pPrefix, const char *pDest, CString *pReport,
		 TRMUnzipProgress *pProgressFn, void *pParam)
{
	const u64 nStart = CTimer::GetClockTicks64 ();
	TProgress Progress = {pProgressFn, pParam, 0, 0, 0, FALSE};
	const std::string Prefix = pPrefix;
	std::string Error;
	unsigned nFiles = 0, nSkipped = 0;
	u64 nBytes = 0;

	FIL Zip;
	if (f_open (&Zip, (std::string (Drive) + pZip).c_str (), FA_READ) != FR_OK)
	{
		pReport->Format ("unzip_open_failed=%s", pZip);
		return FALSE;
	}
	u8 *pIn = static_cast<u8 *> (malloc (InSize));
	u8 *pWindow = static_cast<u8 *> (malloc (TINFL_LZ_DICT_SIZE));
	tinfl_decompressor *pInflate = static_cast<tinfl_decompressor *> (malloc (sizeof (tinfl_decompressor)));
	std::string Central;

	do
	{
		if (pIn == 0 || pWindow == 0 || pInflate == 0)
		{
			Error = "no_memory";
			break;
		}

		// the end of central directory record, in the last 16 KB (a comment up to that long may follow it; the
		// catalog's zips have none)
		const FSIZE_t nSize = f_size (&Zip);
		const UINT nTail = nSize < InSize ? (UINT) nSize : InSize;
		if (nTail < 22 || !ReadAt (&Zip, nSize - nTail, pIn, nTail))
		{
			Error = "not_a_zip";
			break;
		}
		int nEnd = -1;
		for (int i = (int) nTail - 22; i >= 0; i--)
		{
			if (LE32 (pIn + i) == 0x06054B50)
			{
				nEnd = i;
				break;
			}
		}
		if (nEnd < 0)
		{
			Error = "no_central_directory";
			break;
		}
		const unsigned nEntries = LE16 (pIn + nEnd + 10);
		const u32 nCentralSize = LE32 (pIn + nEnd + 12);
		const u32 nCentralAt = LE32 (pIn + nEnd + 16);
		if (nCentralSize > CentralMax || (FSIZE_t) nCentralAt + nCentralSize > nSize)
		{
			Error = "bad_central_directory";
			break;
		}
		Central.resize (nCentralSize);
		if (nCentralSize > 0 && !ReadAt (&Zip, nCentralAt, &Central[0], nCentralSize))
		{
			Error = "read_central_directory";
			break;
		}

		size_t nAt = 0;
		for (unsigned nEntry = 0; nEntry < nEntries && Error.empty (); nEntry++)
		{
			const u8 *p = reinterpret_cast<const u8 *> (Central.data ()) + nAt;
			if (nAt + 46 > Central.size () || LE32 (p) != 0x02014B50)
			{
				Error = "bad_entry";
				break;
			}
			const unsigned nFlags = LE16 (p + 8);
			const unsigned nMethod = LE16 (p + 10);
			const u32 nCRC = LE32 (p + 16);
			const u32 nCompressed = LE32 (p + 20);
			const u32 nUncompressed = LE32 (p + 24);
			const unsigned nName = LE16 (p + 28);
			const unsigned nExtra = LE16 (p + 30);
			const unsigned nComment = LE16 (p + 32);
			const u32 nLocal = LE32 (p + 42);
			if (nAt + 46 + nName > Central.size ())
			{
				Error = "bad_entry";
				break;
			}
			const std::string Name (reinterpret_cast<const char *> (p + 46), nName);
			nAt += 46 + nName + nExtra + nComment;

			if (Name.compare (0, Prefix.size (), Prefix) != 0)
			{
				nSkipped++;
				continue;
			}
			std::string Rest = Name.substr (Prefix.size ());
			const boolean bFolder = !Rest.empty () && Rest.back () == '/';
			if (bFolder)
			{
				Rest.pop_back ();
			}
			if (Rest.empty ())
			{
				continue;
			}
			if (!SafeName (Rest))
			{
				Error = "unsafe_name=" + Name;
				break;
			}
			const std::string Target = std::string (Drive) + pDest + "/" + Rest;
			if (bFolder)
			{
				if (!MakeParents (Target + "/"))
				{
					Error = "mkdir=" + Rest;
				}
				continue;
			}
			if (nFlags & 1)
			{
				Error = "encrypted=" + Rest;
				break;
			}
			if (nMethod != 0 && nMethod != 8)
			{
				Error = "method=" + Rest;
				break;
			}

			u8 Local[30];
			if (!ReadAt (&Zip, nLocal, Local, sizeof Local) || LE32 (Local) != 0x04034B50)
			{
				Error = "bad_local_header=" + Rest;
				break;
			}
			if (f_lseek (&Zip, (FSIZE_t) nLocal + 30 + LE16 (Local + 26) + LE16 (Local + 28)) != FR_OK)
			{
				Error = "seek=" + Rest;
				break;
			}
			FIL Out;
			if (!MakeParents (Target) || f_open (&Out, Target.c_str (), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
			{
				Error = "create=" + Rest;
				break;
			}
			u32 nWritten, nGotCRC;
			Progress.nNext = 512u << 10;
			const boolean bCopied = CopyEntry (&Zip, &Out, nMethod, nCompressed, pIn, pWindow, pInflate, &nWritten,
							   &nGotCRC, &Progress);
			const boolean bClosed = f_close (&Out) == FR_OK;
			if (Progress.bStopped)
			{
				Error = "cancelled";
				break;
			}
			if (!bCopied || !bClosed)
			{
				Error = "write_or_corrupt=" + Rest;
				break;
			}
			if (nWritten != nUncompressed || nGotCRC != nCRC)
			{
				Error = "crc_or_size=" + Rest;
				break;
			}
			nFiles++;
			nBytes += nWritten;
			Progress.nFiles = nFiles;
			Progress.nBytes = nBytes;
			Progress.nNext = 0;
			if (!Tell (&Progress, 0))
			{
				Error = "cancelled";
				break;
			}
		}
	}
	while (0);

	f_close (&Zip);
	free (pInflate);
	free (pWindow);
	free (pIn);

	const unsigned nMs = (unsigned) ((CTimer::GetClockTicks64 () - nStart) / 1000);
	if (!Error.empty ())
	{
		pReport->Format ("unzip_failed=%s files=%u ms=%u", Error.c_str (), nFiles, nMs);
		return FALSE;
	}
	pReport->Format ("files=%u bytes=%llu skipped=%u unzip_ms=%u", nFiles, (unsigned long long) nBytes, nSkipped, nMs);
	return TRUE;
}
