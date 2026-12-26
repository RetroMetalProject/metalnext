// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmfiles: files on the SD card over the host link. See rmfiles.h.
#include "rmfiles.h"
#include "rmprotect.h"

#include <circle/logger.h>
#include <circle/util.h>
#include "rmclock.h"
#include "rmsettings.h"

static const char From[] = "rmfiles";
static const char Drive[] = "SD:";

// ---- CRC-32 (zlib's), base64, percent-encoding --------------------------------------------------

static u32 Crc32 (u32 nCRC, const u8 *pData, unsigned nLength)
{
	static u32 s_Table[256];
	if (s_Table[1] == 0)
	{
		for (u32 i = 0; i < 256; i++)
		{
			u32 c = i;
			for (unsigned k = 0; k < 8; k++)
			{
				c = c & 1 ? 0xEDB88320U ^ (c >> 1) : c >> 1;
			}
			s_Table[i] = c;
		}
	}

	nCRC = ~nCRC;
	while (nLength--)
	{
		nCRC = s_Table[(nCRC ^ *pData++) & 0xFF] ^ (nCRC >> 8);
	}

	return ~nCRC;
}

static const char s_B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Into a plain buffer, appended once: CString::Append reallocates and copies the whole string on
// every call, which made a 2 KB chunk cost more than a frame
static void Base64Encode (const u8 *pData, unsigned nLength, CString *pOut)
{
	char Text[(RMFILES_CHUNK_MAX + 2) / 3 * 4 + 1];
	char *p = Text;
	for (unsigned i = 0; i < nLength; i += 3)
	{
		u32 n = pData[i] << 16;
		if (i + 1 < nLength) n |= pData[i + 1] << 8;
		if (i + 2 < nLength) n |= pData[i + 2];
		*p++ = s_B64[(n >> 18) & 63];
		*p++ = s_B64[(n >> 12) & 63];
		*p++ = i + 1 < nLength ? s_B64[(n >> 6) & 63] : '=';
		*p++ = i + 2 < nLength ? s_B64[n & 63] : '=';
	}
	*p = '\0';
	pOut->Append (Text);
}

static int Base64Value (char ch)
{
	if (ch >= 'A' && ch <= 'Z') return ch - 'A';
	if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
	if (ch >= '0' && ch <= '9') return ch - '0' + 52;
	if (ch == '+') return 62;
	if (ch == '/') return 63;
	return -1;
}

// Returns the number of bytes decoded, or -1 if the text isn't base64 or doesn't fit
static int Base64Decode (const char *pText, u8 *pOut, unsigned nMax)
{
	unsigned nOut = 0;
	u32 nBits = 0;
	unsigned nCount = 0;
	for (; *pText != '\0' && *pText != '='; pText++)
	{
		int v = Base64Value (*pText);
		if (v < 0)
		{
			return -1;
		}
		nBits = nBits << 6 | v;
		if (++nCount == 4)
		{
			if (nOut + 3 > nMax) return -1;
			pOut[nOut++] = nBits >> 16;
			pOut[nOut++] = nBits >> 8;
			pOut[nOut++] = nBits;
			nBits = 0;
			nCount = 0;
		}
	}
	if (nCount == 2 || nCount == 3)
	{
		if (nOut + nCount - 1 > nMax) return -1;
		nBits <<= 6 * (4 - nCount);
		pOut[nOut++] = nBits >> 16;
		if (nCount == 3) pOut[nOut++] = nBits >> 8;
	}
	else if (nCount == 1)
	{
		return -1;
	}

	return nOut;
}

static boolean ParseHex32 (const char *pText, u32 *pValue)
{
	u32 n = 0;
	unsigned nDigits = 0;
	for (; *pText != '\0'; pText++, nDigits++)
	{
		const char ch = *pText;
		unsigned d;
		if (ch >= '0' && ch <= '9')		d = ch - '0';
		else if (ch >= 'a' && ch <= 'f')	d = ch - 'a' + 10;
		else if (ch >= 'A' && ch <= 'F')	d = ch - 'A' + 10;
		else					return FALSE;
		n = n << 4 | d;
	}
	*pValue = n;

	return nDigits >= 1 && nDigits <= 8;
}

static boolean ParseDecimal (const char *pText, u32 *pValue)
{
	u64 n = 0;
	if (*pText == '\0')
	{
		return FALSE;
	}
	for (; *pText != '\0'; pText++)
	{
		if (*pText < '0' || *pText > '9')
		{
			return FALSE;
		}
		n = n * 10 + (*pText - '0');
		if (n > 0xFFFFFFFFU)
		{
			return FALSE;
		}
	}
	*pValue = (u32) n;

	return TRUE;
}

// Names in replies: '%', ' ' and '@' are percent-encoded, like the host's paths
static void AppendName (CString *pOut, const char *pName)
{
	for (; *pName != '\0'; pName++)
	{
		const char ch = *pName;
		if (ch == '%' || ch == ' ' || ch == '@' || (u8) ch < 0x21 || (u8) ch > 0x7E)
		{
			CString Hex;
			Hex.Format ("%%%02X", (unsigned) (u8) ch);
			pOut->Append (Hex);
		}
		else
		{
			pOut->Append (ch);
		}
	}
}

// "APPS/nes%20x/a.img" -> "SD:/APPS/nes x/a.img". Refuses "..", "\", ":", empty parts and bad escapes.
// pRelative gets the decoded path without the drive.
static boolean MakePath (const char *pEncoded, char *pFull, char *pRelative = 0)
{
	char Decoded[RMFILES_PATH_MAX];
	unsigned n = 0;
	while (*pEncoded == '/')
	{
		pEncoded++;
	}
	for (const char *p = pEncoded; *p != '\0'; p++)
	{
		char ch = *p;
		if (ch == '%')
		{
			u32 v;
			char Hex[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
			if (!ParseHex32 (Hex, &v) || Hex[1] == '\0')
			{
				return FALSE;
			}
			ch = (char) v;
			p += 2;
		}
		if (ch == '\\' || ch == ':' || ch == '\0' || n >= sizeof Decoded - 1)
		{
			return FALSE;
		}
		Decoded[n++] = ch;
	}
	while (n > 0 && Decoded[n - 1] == '/')
	{
		n--;
	}
	Decoded[n] = '\0';

	// no "." or ".." parts, no empty parts
	const char *pPart = Decoded;
	while (*pPart != '\0')
	{
		const char *pEnd = strchr (pPart, '/');
		unsigned nPart = pEnd ? (unsigned) (pEnd - pPart) : strlen (pPart);
		if (   nPart == 0
		    || (nPart == 1 && pPart[0] == '.')
		    || (nPart == 2 && pPart[0] == '.' && pPart[1] == '.'))
		{
			return FALSE;
		}
		pPart += nPart + (pEnd ? 1 : 0);
	}

	strcpy (pFull, Drive);
	strcat (pFull, "/");
	if (strlen (Drive) + 1 + n >= RMFILES_PATH_MAX - 6)	// room for ".part"
	{
		return FALSE;
	}
	strcat (pFull, Decoded);
	if (pRelative != 0)
	{
		strcpy (pRelative, Decoded);
	}

	return TRUE;
}

unsigned CRMFiles::Protection (const char *pRelative)
{
	return RMProtection (pRelative);	// rmprotect.h: the rule, shared with code without Circle
}

static void FatError (CString *pReply, const char *pWhat, FRESULT Result)
{
	pReply->Format ("%s fresult=%d", pWhat, (int) Result);
}

// ---- CRMFiles -------------------------------------------------------------------------------------

CRMFiles::CRMFiles (CInterruptSystem *pInterrupt, CTimer *pTimer)
:	m_EMMC (pInterrupt, pTimer),		// no ACT LED: the app's heartbeat owns it
	m_bMounted (FALSE),
	m_bPutOpen (FALSE),
	m_nPutSize (0),
	m_nPutCRC (0),
	m_nPutPos (0),
	m_bGetOpen (FALSE)
{
}

CRMFiles::~CRMFiles (void)
{
	AbortPut ();
	CloseGet ();
	if (m_bMounted)
	{
		f_mount (0, Drive, 0);
	}
}

boolean CRMFiles::Initialize (void)
{
	if (!m_EMMC.Initialize ())
	{
		CLogger::Get ()->Write (From, LogError, "the SD card did not start");
		return FALSE;
	}

	FRESULT Result = f_mount (&m_FileSystem, Drive, 1);
	if (Result != FR_OK)
	{
		CLogger::Get ()->Write (From, LogError, "cannot mount %s (fresult %d)", Drive, (int) Result);
		return FALSE;
	}
	m_bMounted = TRUE;
	CRMSettings::Get ()->Load ();		// settings.txt: every app's players, zone...
	CRMClock::TakeTime ();			// the time the last kernel left

	return TRUE;
}

void CRMFiles::Register (CRMLink *pLink)
{
	pLink->Register ("df", CmdDf, this, "free and total bytes on the card");
	pLink->Register ("ls", CmdLs, this, "ls [path] [skip]: name/ for folders, name:size for files");
	pLink->Register ("stat", CmdStat, this, "stat path: size and whether it is a folder");
	pLink->Register ("mkdir", CmdMkdir, this, "mkdir path");
	pLink->Register ("rm", CmdRm, this, "rm path: a file or an empty folder; never a boot file");
	pLink->Register ("mv", CmdMv, this, "mv from to: rename or move a file or a folder; never a boot file, never onto one there");
	pLink->Register ("put", CmdPut, this, "put path size crc32 [force]: start an upload");
	pLink->Register ("w", CmdW, this, "w offset crc32 base64: the next chunk of the upload");
	pLink->Register ("get", CmdGet, this, "get path offset length: a chunk of a file, as base64");
}

boolean CRMFiles::CmdDf (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMFiles *pThis = (CRMFiles *) pParam;
	DWORD nFreeClusters;
	FATFS *pFS;
	FRESULT Result = f_getfree (Drive, &nFreeClusters, &pFS);
	if (Result != FR_OK)
	{
		FatError (pReply, "df", Result);
		return FALSE;
	}

	const u64 nClusterBytes = (u64) pFS->csize * 512;
	pReply->Format ("free=%lu total=%lu", (unsigned long) (nFreeClusters * nClusterBytes),
			(unsigned long) ((pFS->n_fatent - 2) * nClusterBytes));
	(void) pThis;

	return TRUE;
}

boolean CRMFiles::CmdLs (int argc, char **argv, CString *pReply, void *pParam)
{
	char Path[RMFILES_PATH_MAX];
	if (!MakePath (argc >= 2 ? argv[1] : "", Path))
	{
		*pReply = "bad_path";
		return FALSE;
	}
	u32 nSkip = 0;
	if (argc >= 3 && !ParseDecimal (argv[2], &nSkip))
	{
		*pReply = "usage: ls [path] [skip]";
		return FALSE;
	}

	FATFS_DIR Directory;
	FRESULT Result = f_opendir (&Directory, Path);
	if (Result != FR_OK)
	{
		FatError (pReply, "opendir", Result);
		return FALSE;
	}

	CString Entries;
	unsigned nIndex = 0, nListed = 0;
	boolean bMore = FALSE;
	FILINFO Info;
	while ((Result = f_readdir (&Directory, &Info)) == FR_OK && Info.fname[0] != '\0')
	{
		if (nIndex++ < nSkip)
		{
			continue;
		}
		if (Entries.GetLength () > 700)		// keep the reply line short; the host asks again
		{
			bMore = TRUE;
			break;
		}

		Entries.Append (" ");
		AppendName (&Entries, Info.fname);
		if (Info.fattrib & AM_DIR)
		{
			Entries.Append ("/");
		}
		else
		{
			CString Size;
			Size.Format (":%lu", (unsigned long) Info.fsize);
			Entries.Append (Size);
		}
		nListed++;
	}
	f_closedir (&Directory);

	pReply->Format ("n=%u next=%u more=%d", nListed, nSkip + nListed, bMore ? 1 : 0);
	pReply->Append (Entries);

	return TRUE;
}

boolean CRMFiles::CmdStat (int argc, char **argv, CString *pReply, void *pParam)
{
	char Path[RMFILES_PATH_MAX], Relative[RMFILES_PATH_MAX];
	if (argc < 2 || !MakePath (argv[1], Path, Relative))
	{
		*pReply = "usage: stat path";
		return FALSE;
	}
	if (Relative[0] == '\0')
	{
		*pReply = "size=0 dir=1 protect=0";
		return TRUE;
	}

	FILINFO Info;
	FRESULT Result = f_stat (Path, &Info);
	if (Result != FR_OK)
	{
		*pReply = Result == FR_NO_FILE || Result == FR_NO_PATH ? "not_found" : "stat_failed";
		return FALSE;
	}

	pReply->Format ("size=%lu dir=%d protect=%u name=", (unsigned long) Info.fsize,
			Info.fattrib & AM_DIR ? 1 : 0, Protection (Relative));
	AppendName (pReply, Info.fname);		// the name as the card spells it

	return TRUE;
}

boolean CRMFiles::CmdMkdir (int argc, char **argv, CString *pReply, void *pParam)
{
	char Path[RMFILES_PATH_MAX], Relative[RMFILES_PATH_MAX];
	if (argc < 2 || !MakePath (argv[1], Path, Relative) || Relative[0] == '\0')
	{
		*pReply = "usage: mkdir path";
		return FALSE;
	}

	FRESULT Result = f_mkdir (Path);
	if (Result != FR_OK)
	{
		FatError (pReply, Result == FR_EXIST ? "exists" : "mkdir", Result);
		return FALSE;
	}

	return TRUE;
}

boolean CRMFiles::CmdRm (int argc, char **argv, CString *pReply, void *pParam)
{
	char Path[RMFILES_PATH_MAX], Relative[RMFILES_PATH_MAX];
	if (argc < 2 || !MakePath (argv[1], Path, Relative) || Relative[0] == '\0')
	{
		*pReply = "usage: rm path";
		return FALSE;
	}
	if (Protection (Relative) != 0)
	{
		*pReply = "protected";
		return FALSE;
	}
	((CRMFiles *) pParam)->CloseGet ();

	FILINFO Info;
	FRESULT Result = f_stat (Path, &Info);
	if (Result != FR_OK)
	{
		*pReply = "not_found";
		return FALSE;
	}

	Result = f_unlink (Path);		// a folder only if it is empty
	if (Result != FR_OK)
	{
		FatError (pReply, Result == FR_DENIED ? "denied_or_not_empty" : "rm", Result);
		return FALSE;
	}

	pReply->Format ("removed size=%lu dir=%d name=", (unsigned long) Info.fsize,
			Info.fattrib & AM_DIR ? 1 : 0);
	AppendName (pReply, Info.fname);

	return TRUE;
}

// RaspMetal (MetalNext's rename: its 1 GB folder moved in place): FatFs's f_rename, a file or a folder
// to another name or folder on the card, nothing copied. Neither side a boot file; the destination must not exist
boolean CRMFiles::CmdMv (int argc, char **argv, CString *pReply, void *pParam)
{
	char From[RMFILES_PATH_MAX], FromRelative[RMFILES_PATH_MAX];
	char To[RMFILES_PATH_MAX], ToRelative[RMFILES_PATH_MAX];
	if (   argc < 3
	    || !MakePath (argv[1], From, FromRelative) || FromRelative[0] == '\0'
	    || !MakePath (argv[2], To, ToRelative) || ToRelative[0] == '\0')
	{
		*pReply = "usage: mv from to";
		return FALSE;
	}
	if (Protection (FromRelative) != 0 || Protection (ToRelative) != 0)
	{
		*pReply = "protected";
		return FALSE;
	}
	((CRMFiles *) pParam)->CloseGet ();

	FILINFO Info;
	if (f_stat (From, &Info) != FR_OK)
	{
		*pReply = "not_found";
		return FALSE;
	}
	FILINFO There;
	if (f_stat (To, &There) == FR_OK)
	{
		*pReply = "exists";
		return FALSE;
	}

	const FRESULT Result = f_rename (From, To);
	if (Result != FR_OK)
	{
		FatError (pReply, "mv", Result);
		return FALSE;
	}

	pReply->Format ("moved size=%lu dir=%d name=", (unsigned long) Info.fsize, Info.fattrib & AM_DIR ? 1 : 0);
	AppendName (pReply, Info.fname);

	return TRUE;
}

boolean CRMFiles::CmdPut (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMFiles *pThis = (CRMFiles *) pParam;
	char Relative[RMFILES_PATH_MAX];
	u32 nSize, nCRC;
	if (   argc < 4
	    || !MakePath (argv[1], pThis->m_PutPath, Relative)
	    || Relative[0] == '\0'
	    || !ParseDecimal (argv[2], &nSize)
	    || !ParseHex32 (argv[3], &nCRC))
	{
		*pReply = "usage: put path size crc32 [force]";
		return FALSE;
	}

	const unsigned nProtection = Protection (Relative);
	const boolean bForce = argc >= 5 && strcmp (argv[4], "force") == 0;
	if (nProtection == 1 || (nProtection >= 2 && !bForce))
	{
		*pReply = nProtection == 1 ? "protected" : "protected_use_force";
		return FALSE;
	}

	pThis->AbortPut ();		// a new upload replaces an unfinished one
	pThis->CloseGet ();

	strcpy (pThis->m_PartPath, pThis->m_PutPath);
	strcat (pThis->m_PartPath, ".part");
	FRESULT Result = f_open (&pThis->m_PutFile, pThis->m_PartPath, FA_WRITE | FA_CREATE_ALWAYS);
	if (Result != FR_OK)
	{
		FatError (pReply, "open", Result);
		return FALSE;
	}
	pThis->m_bPutOpen = TRUE;
	pThis->m_nPutSize = nSize;
	pThis->m_nPutCRC = nCRC;
	pThis->m_nPutPos = 0;

	if (nSize == 0)
	{
		return pThis->FinishPut (pReply);
	}

	*pReply = "pos=0";

	return TRUE;
}

boolean CRMFiles::CmdW (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMFiles *pThis = (CRMFiles *) pParam;
	if (!pThis->m_bPutOpen)
	{
		*pReply = "no_upload";
		return FALSE;
	}

	u32 nOffset, nCRC;
	u8 Data[RMFILES_CHUNK_MAX];
	int nLength;
	if (   argc < 4
	    || !ParseDecimal (argv[1], &nOffset)
	    || !ParseHex32 (argv[2], &nCRC)
	    || (nLength = Base64Decode (argv[3], Data, sizeof Data)) <= 0)
	{
		*pReply = "usage: w offset crc32 base64";
		return FALSE;
	}

	// a chunk out of order is refused with the position the host must resend from
	if (nOffset != pThis->m_nPutPos)
	{
		pReply->Format ("pos=%u out_of_order", pThis->m_nPutPos);
		return FALSE;
	}
	if (Crc32 (0, Data, nLength) != nCRC)
	{
		pReply->Format ("pos=%u bad_crc", pThis->m_nPutPos);
		return FALSE;
	}
	if (pThis->m_nPutPos + nLength > pThis->m_nPutSize)
	{
		pThis->AbortPut ();
		*pReply = "too_long";
		return FALSE;
	}

	UINT nWritten;
	FRESULT Result = f_write (&pThis->m_PutFile, Data, nLength, &nWritten);
	if (Result != FR_OK || nWritten != (UINT) nLength)
	{
		pThis->AbortPut ();
		FatError (pReply, "write", Result);
		return FALSE;
	}
	pThis->m_nPutPos += nLength;

	if (pThis->m_nPutPos == pThis->m_nPutSize)
	{
		return pThis->FinishPut (pReply);
	}

	pReply->Format ("pos=%u", pThis->m_nPutPos);

	return TRUE;
}

// Close the .part file, read it back, check its size and CRC, then rename it over the target
boolean CRMFiles::FinishPut (CString *pReply)
{
	f_close (&m_PutFile);
	m_bPutOpen = FALSE;

	FIL File;
	FRESULT Result = f_open (&File, m_PartPath, FA_READ);
	if (Result != FR_OK)
	{
		f_unlink (m_PartPath);
		FatError (pReply, "reopen", Result);
		return FALSE;
	}

	u8 Buffer[RMFILES_CHUNK_MAX];
	u32 nCRC = 0, nSize = 0;
	UINT nRead;
	while ((Result = f_read (&File, Buffer, sizeof Buffer, &nRead)) == FR_OK && nRead > 0)
	{
		nCRC = Crc32 (nCRC, Buffer, nRead);
		nSize += nRead;
	}
	f_close (&File);

	if (Result != FR_OK || nSize != m_nPutSize || nCRC != m_nPutCRC)
	{
		f_unlink (m_PartPath);
		pReply->Format ("readback_mismatch size=%u crc=%08x", nSize, nCRC);
		return FALSE;
	}

	f_unlink (m_PutPath);			// FatFs won't rename over an existing file
	Result = f_rename (m_PartPath, m_PutPath);
	if (Result != FR_OK)
	{
		FatError (pReply, "rename", Result);
		return FALSE;
	}

	pReply->Format ("pos=%u done crc=%08x", nSize, nCRC);

	return TRUE;
}

void CRMFiles::CloseGet (void)
{
	if (m_bGetOpen)
	{
		f_close (&m_GetFile);
		m_bGetOpen = FALSE;
	}
}

void CRMFiles::AbortPut (void)
{
	if (m_bPutOpen)
	{
		f_close (&m_PutFile);
		f_unlink (m_PartPath);
		m_bPutOpen = FALSE;
	}
}

boolean CRMFiles::CmdGet (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMFiles *pThis = (CRMFiles *) pParam;
	char Path[RMFILES_PATH_MAX], Relative[RMFILES_PATH_MAX];
	u32 nOffset, nLength;
	if (   argc < 4
	    || !MakePath (argv[1], Path, Relative)
	    || !ParseDecimal (argv[2], &nOffset)
	    || !ParseDecimal (argv[3], &nLength)
	    || nLength > RMFILES_CHUNK_MAX)
	{
		*pReply = "usage: get path offset length (length up to 2048)";
		return FALSE;
	}
	if (Protection (Relative) == 3)
	{
		*pReply = "private";		// the Wi-Fi keys
		return FALSE;
	}

	// open from the start of a transfer (offset 0): a file rewritten since the last get (the launcher's
	// settings, an upload through FILES) is read anew, not through the old file's handle
	if (!pThis->m_bGetOpen || strcmp (pThis->m_GetPath, Path) != 0 || nOffset == 0)
	{
		pThis->CloseGet ();
		FRESULT Result = f_open (&pThis->m_GetFile, Path, FA_READ);
		if (Result != FR_OK)
		{
			*pReply = Result == FR_NO_FILE || Result == FR_NO_PATH ? "not_found" : "open_failed";
			return FALSE;
		}
		pThis->m_bGetOpen = TRUE;
		strcpy (pThis->m_GetPath, Path);
	}

	FIL *pFile = &pThis->m_GetFile;
	u8 Data[RMFILES_CHUNK_MAX];
	UINT nRead = 0;
	FRESULT Result = FR_OK;
	if (f_tell (pFile) != nOffset)
	{
		Result = f_lseek (pFile, nOffset);
	}
	if (Result == FR_OK)
	{
		Result = f_read (pFile, Data, nLength, &nRead);
	}
	const u32 nSize = f_size (pFile);
	if (Result != FR_OK || nOffset + nRead >= nSize)
	{
		pThis->CloseGet ();	// failed, or read to the end: no handle left open on the file
	}
	if (Result != FR_OK)
	{
		FatError (pReply, "read", Result);
		return FALSE;
	}

	pReply->Format ("size=%u n=%u crc=%08x data=", nSize, (unsigned) nRead, Crc32 (0, Data, nRead));
	Base64Encode (Data, nRead, pReply);

	return TRUE;
}
