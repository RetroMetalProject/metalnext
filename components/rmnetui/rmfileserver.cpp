// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// The FILE SERVER: the card in a browser (rmnetui; its page and server). See rmfileserver.h.
#include "rmfileserver.h"

#include <circle/logger.h>
#include <circle/machineinfo.h>
#include <circle/net/in.h>
#include <circle/net/ipaddress.h>
#include <circle/netdevice.h>
#include <circle/sched/scheduler.h>
#include <circle/string.h>
#include <circle/timer.h>
#include <circle/util.h>
#include <string.h>			// strrchr (every app with rmnetui is a standard-library kernel)
#include "fsweb.h"
#include "rmfatfs.h"
#include "rmfiles.h"

// Every buffer within Circle's heap buckets (HEAP_BLOCK_BUCKET_SIZES, 512 KB the largest): reused once freed
#define CONNECTIONS_MAX	8			// browsers' connections at once (a page opens up to six)
#define IN_SIZE		0x4000			// a connection's input: request lines, a form, a body's segments
#define OUT_SIZE	0x80000			// its answers: a page, a folder's list, a file's pieces
#define CHUNK		0x10000			// a file read or written in pieces this big
#define IDLE_US		5000000			// a connection waits this long for its next request
#define BODY_US		30000000		// and this long for each piece of a request
#define ZIP_ENTRIES	4096			// a ZIP's files and folders at most
#define ZIP_NAMES	0x40000			// and their names' room
#define DEPTH_MAX	32			// a folder deleted or counted: how deep its folders go
#define PIN_TRIES	5			// wrong PINs in a row before a pause
#define PIN_PAUSE_S	30

static const char From[] = "files";

TFilesStatus g_Files;

static const rmlook_deco_t s_NoDeco = {RMLOOK_DECO_NONE, 0, {0}};
static TFilesApp s_App = {"RETROMETAL", "RetroMetal", 0, 0, 0, 0, 0};

void CFilesServer::SetApp (const TFilesApp &rApp)
{
	s_App = rApp;
}

void CFilesServer::NewPin (void)
{
	// the microsecond the user turned the server on, mixed: not guessable from the network
	u64 n = CTimer::GetClockTicks64 () * 6364136223846793005ULL + 1442695040888963407ULL;
	n ^= n >> 29;
	CString Pin;
	Pin.Format ("%04u", (unsigned) (n % 10000));
	strcpy (g_Files.Pin, Pin);
	g_Files.nPinWrong = 0;
	g_Files.nPinPausedUntil = 0;
	g_Files.nChanges++;
}

/* ---------------------------------------------------------------- text */

struct TOut
{
	u8		*p;
	unsigned	n, nMax;
};

static void Append (TOut &O, const char *s)
{
	while (*s != '\0' && O.n < O.nMax)
	{
		O.p[O.n++] = (u8) *s++;
	}
}

static void AppendChar (TOut &O, char c)
{
	if (O.n < O.nMax)
	{
		O.p[O.n++] = (u8) c;
	}
}

static void AppendUnsigned (TOut &O, u64 n)
{
	char Digits[24];
	unsigned k = 0;
	do { Digits[k++] = (char) ('0' + n % 10); n /= 10; } while (n != 0);
	while (k > 0) AppendChar (O, Digits[--k]);
}

// A character of the card's code page (FatFs's 850) as UTF-8
static void AppendOem (TOut &O, u8 c)
{
	if (c < 0x80)
	{
		AppendChar (O, (char) c);
		return;
	}
	const unsigned u = ff_oem2uni (c, FF_CODE_PAGE);
	if (u == 0)
	{
		AppendChar (O, '?');
	}
	else if (u < 0x800)
	{
		AppendChar (O, (char) (0xC0 | u >> 6));
		AppendChar (O, (char) (0x80 | (u & 0x3F)));
	}
	else
	{
		AppendChar (O, (char) (0xE0 | u >> 12));
		AppendChar (O, (char) (0x80 | (u >> 6 & 0x3F)));
		AppendChar (O, (char) (0x80 | (u & 0x3F)));
	}
}

static void AppendHtml (TOut &O, const char *s)		// the card's text in a page or an attribute
{
	for (; *s != '\0'; s++)
	{
		switch (*s)
		{
		case '&':	Append (O, "&amp;");	break;
		case '<':	Append (O, "&lt;");	break;
		case '>':	Append (O, "&gt;");	break;
		case '"':	Append (O, "&quot;");	break;
		case '\'':	Append (O, "&#39;");	break;
		default:	AppendOem (O, (u8) *s);	break;
		}
	}
}

static void AppendJson (TOut &O, const char *s)		// the card's text as a JSON string, quotes included
{
	static const char Hex[] = "0123456789abcdef";
	AppendChar (O, '"');
	for (; *s != '\0'; s++)
	{
		const u8 c = (u8) *s;
		if (c == '"' || c == '\\')
		{
			AppendChar (O, '\\');
			AppendChar (O, (char) c);
		}
		else if (c < 0x20)
		{
			Append (O, "\\u00");
			AppendChar (O, Hex[c >> 4]);
			AppendChar (O, Hex[c & 15]);
		}
		else
		{
			AppendOem (O, c);
		}
	}
	AppendChar (O, '"');
}

static void AppendUrl (TOut &O, const char *s)		// a card path in a link, '/' kept, as UTF-8
{
	static const char Hex[] = "0123456789ABCDEF";
	u8 Utf8[4];
	for (; *s != '\0'; s++)
	{
		TOut T = {Utf8, 0, sizeof Utf8};
		AppendOem (T, (u8) *s);
		for (unsigned i = 0; i < T.n; i++)
		{
			const u8 c = Utf8[i];
			if (   (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
			    || c == '-' || c == '_' || c == '.' || c == '~' || c == '/')
			{
				AppendChar (O, (char) c);
			}
			else
			{
				AppendChar (O, '%');
				AppendChar (O, Hex[c >> 4]);
				AppendChar (O, Hex[c & 15]);
			}
		}
	}
}

static void FormatSize (u64 nBytes, CString *pOut)
{
	if (nBytes >= 1024ULL * 1024 * 1024)
	{
		pOut->Format ("%u.%u GB", (unsigned) (nBytes >> 30), (unsigned) ((nBytes % (1ULL << 30)) * 10 >> 30));
	}
	else if (nBytes >= 1024 * 1024)
	{
		pOut->Format ("%u.%u MB", (unsigned) (nBytes >> 20), (unsigned) ((nBytes % (1 << 20)) * 10 >> 20));
	}
	else
	{
		pOut->Format ("%u KB", (unsigned) ((nBytes + 1023) / 1024));
	}
}

static int HexValue (char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// UTF-8 from the browser into the card's code page in place ('_' for what it hasn't)
static void Utf8ToOem (char *p)
{
	const u8 *s = (const u8 *) p;
	char *d = p;
	while (*s != 0)
	{
		unsigned u = *s++, nMore = 0;
		if (u >= 0xF0)		{ u &= 0x07; nMore = 3; }
		else if (u >= 0xE0)	{ u &= 0x0F; nMore = 2; }
		else if (u >= 0xC0)	{ u &= 0x1F; nMore = 1; }
		else if (u >= 0x80)	{ *d++ = '_'; continue; }
		for (; nMore > 0 && (*s & 0xC0) == 0x80; nMore--)
		{
			u = u << 6 | (*s++ & 0x3F);
		}
		if (u < 0x80)
		{
			*d++ = (char) u;
		}
		else
		{
			const unsigned c = ff_uni2oem (u, FF_CODE_PAGE);
			*d++ = c != 0 && c < 0x100 ? (char) c : '_';
		}
	}
	*d = '\0';
}

// %XX and (in form data and queries) '+' decoded, up to '&' (forms) or the end; then from UTF-8 into the card's code page
static void Decode (const char *p, char *pOut, unsigned nMax, boolean bForm = TRUE)
{
	unsigned n = 0;
	for (; *p != '\0' && (*p != '&' || !bForm); p++)
	{
		char c = *p;
		if (c == '+' && bForm)
		{
			c = ' ';
		}
		else if (c == '%' && HexValue (p[1]) >= 0 && HexValue (p[2]) >= 0)
		{
			c = (char) (HexValue (p[1]) * 16 + HexValue (p[2]));
			p += 2;
		}
		if (n < nMax - 1)
		{
			pOut[n++] = c;
		}
	}
	pOut[n] = '\0';
	Utf8ToOem (pOut);
}

// name=value in a query or form data; FALSE if not there
static boolean Param (const char *pQuery, const char *pName, char *pOut, unsigned nMax)
{
	const unsigned nName = strlen (pName);
	for (const char *p = pQuery; p != 0 && *p != '\0'; )
	{
		if (strncmp (p, pName, nName) == 0 && p[nName] == '=')
		{
			Decode (p + nName + 1, pOut, nMax);
			return TRUE;
		}
		p = strchr (p, '&');
		if (p != 0)
		{
			p++;
		}
	}
	pOut[0] = '\0';

	return FALSE;
}

// A folder from the card's root, without "..", "\" or a leading or trailing '/'; FALSE if refused
static boolean SafePath (const char *pIn, char *pOut, unsigned nMax)
{
	while (*pIn == '/')
	{
		pIn++;
	}
	if (strlen (pIn) >= nMax || strchr (pIn, '\\') != 0 || strchr (pIn, ':') != 0)
	{
		return FALSE;
	}
	strcpy (pOut, pIn);
	unsigned n = strlen (pOut);
	while (n > 0 && pOut[n - 1] == '/')
	{
		pOut[--n] = '\0';
	}
	for (const char *p = pOut; (p = strstr (p, "..")) != 0; p += 2)
	{
		if ((p == pOut || p[-1] == '/') && (p[2] == '\0' || p[2] == '/'))
		{
			return FALSE;
		}
	}

	return TRUE;
}

static boolean ValidName (const char *p)	// one name, no folder
{
	return p[0] != '\0' && strchr (p, '/') == 0 && strchr (p, '\\') == 0 && strchr (p, ':') == 0
	       && strcmp (p, ".") != 0 && strcmp (p, "..") != 0;
}

static void Join (const char *pDir, const char *pName, CString *pRelative)
{
	if (pDir[0] == '\0')
	{
		*pRelative = pName;
	}
	else
	{
		pRelative->Format ("%s/%s", pDir, pName);
	}
}

static boolean EqualNoCase (const char *a, const char *b)
{
	for (; *a != '\0' && *b != '\0'; a++, b++)
	{
		const char x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
		if (x != y) return FALSE;
	}
	return *a == *b;
}

// Never written, renamed or removed from here: rmfiles' protected files; the root's overlays/ and what is in it (the
// firmware's, as the root's device trees: the Pi 5 starts with them); the root's firmware/ as a folder (Wi-Fi's chips)
static boolean Untouchable (const char *pRelative)
{
	char Top[10];
	unsigned n = 0;
	while (pRelative[n] != '\0' && pRelative[n] != '/' && n < sizeof Top - 1)
	{
		Top[n] = pRelative[n];
		n++;
	}
	Top[n] = '\0';
	return    CRMFiles::Protection (pRelative) != 0 || EqualNoCase (Top, "overlays")
	       || EqualNoCase (pRelative, "firmware");
}

static void Note (const char *pText)		// a job for the screen's list, newest first
{
	for (unsigned i = FILES_RECENT - 1; i > 0; i--)
	{
		strcpy (g_Files.Recent[i], g_Files.Recent[i - 1]);
	}
	strncpy (g_Files.Recent[0], pText, FILES_TEXT - 1);
	g_Files.Recent[0][FILES_TEXT - 1] = '\0';
	if (g_Files.nRecent < FILES_RECENT)
	{
		g_Files.nRecent++;
	}
	g_Files.nChanges++;
}

static void Now (const char *pText)
{
	strncpy (g_Files.Now, pText, FILES_TEXT - 1);
	g_Files.Now[FILES_TEXT - 1] = '\0';
	g_Files.nChanges++;
}

static void ChangedIn (const char *pDir)
{
	if (strncmp (pDir, "APPS", 4) == 0 && (pDir[4] == '\0' || pDir[4] == '/'))
	{
		g_Files.bRescan = TRUE;
	}
}

// The PIN given against the one on the TV: 0 if it passes, else what the page is told ("wanted", "wrong", "pause")
static const char *PinRefused (const char *pGiven, unsigned *pnWait)
{
	*pnWait = 0;
	if (g_Files.Pin[0] == '\0')
	{
		return 0;
	}
	const unsigned nNow = CTimer::Get ()->GetUptime ();
	if (nNow < g_Files.nPinPausedUntil)
	{
		*pnWait = g_Files.nPinPausedUntil - nNow;
		return "pause";
	}
	if (pGiven[0] == '\0')
	{
		return "wanted";
	}
	if (strcmp (pGiven, g_Files.Pin) == 0)
	{
		g_Files.nPinWrong = 0;
		return 0;
	}
	if (++g_Files.nPinWrong >= PIN_TRIES)
	{
		g_Files.nPinWrong = 0;
		g_Files.nPinPausedUntil = nNow + PIN_PAUSE_S;
		CLogger::Get ()->Write (From, LogWarning, "%u wrong PINs: a pause of %u s", PIN_TRIES, PIN_PAUSE_S);
	}
	g_Files.nChanges++;

	return "wrong";
}

/* ---------------------------------------------------------------- the card */

// A folder walked to the bottom: every folder as it is entered and again once its contents are done, every file; the
// visitor returns FALSE to stop. An explicit stack of open folders, not recursion: a task's stack is small
enum TWalkEvent { WalkFolderIn, WalkFile, WalkFolderOut };
typedef boolean (*TWalkVisit) (void *pParam, TWalkEvent Event, const char *pRelative, const FILINFO *pInfo);

static boolean Walk (const char *pRelative, TWalkVisit pVisit, void *pParam, CString *pError)
{
	char *pPath = new char[FILES_PATH + 8];		// "SD:/" and the path from the root
	FATFS_DIR *pDirs = new FATFS_DIR[DEPTH_MAX];
	FILINFO *pInfo = new FILINFO;
	boolean bOK = pPath != 0 && pDirs != 0 && pInfo != 0;
	unsigned nDepth = 0;
	if (bOK)
	{
		CString Start;
		Start.Format ("SD:/%s", pRelative);
		strncpy (pPath, Start, FILES_PATH + 7);
		pPath[FILES_PATH + 7] = '\0';
		bOK = f_stat (pPath, pInfo) == FR_OK && f_opendir (&pDirs[0], pPath) == FR_OK;
		if (!bOK) pError->Format ("Could not open %s.", pRelative);
		else bOK = (*pVisit) (pParam, WalkFolderIn, pPath + 4, pInfo);
		if (!bOK) f_closedir (&pDirs[0]);
	}
	while (bOK)
	{
		if (f_readdir (&pDirs[nDepth], pInfo) != FR_OK)
		{
			pError->Format ("Could not read %s.", pPath + 4);
			bOK = FALSE;
			break;
		}
		if (pInfo->fname[0] == '\0')			// this folder done
		{
			f_closedir (&pDirs[nDepth]);
			if (!(*pVisit) (pParam, WalkFolderOut, pPath + 4, 0))
			{
				pError->Format ("Stopped at %s.", pPath + 4);
				bOK = FALSE;
				nDepth = nDepth > 0 ? nDepth - 1 : 0;
				break;
			}
			if (nDepth == 0)
			{
				delete pInfo;
				delete [] pDirs;
				delete [] pPath;
				return TRUE;
			}
			nDepth--;
			*strrchr (pPath, '/') = '\0';
			continue;
		}
		const unsigned n = strlen (pPath);
		if (n + 1 + strlen (pInfo->fname) >= FILES_PATH + 7)
		{
			pError->Format ("A path in %s is too long.", pRelative);
			bOK = FALSE;
			break;
		}
		pPath[n] = '/';
		strcpy (pPath + n + 1, pInfo->fname);
		if (pInfo->fattrib & AM_DIR)
		{
			if (nDepth + 1 >= DEPTH_MAX || f_opendir (&pDirs[nDepth + 1], pPath) != FR_OK)
			{
				pError->Format ("Could not open %s.", pPath + 4);
				bOK = FALSE;
				break;
			}
			nDepth++;
			if (!(*pVisit) (pParam, WalkFolderIn, pPath + 4, pInfo))
			{
				pError->Format ("Stopped at %s.", pPath + 4);
				bOK = FALSE;
				break;
			}
			continue;
		}
		if (!(*pVisit) (pParam, WalkFile, pPath + 4, pInfo))
		{
			pError->Format ("Stopped at %s.", pPath + 4);
			bOK = FALSE;
			break;
		}
		pPath[n] = '\0';
	}
	for (unsigned i = 0; i <= nDepth && pDirs != 0 && pInfo != 0; i++) f_closedir (&pDirs[i]);
	delete pInfo;
	delete [] pDirs;
	delete [] pPath;

	return FALSE;
}

struct TCount { unsigned nFiles, nFolders; u64 nBytes; boolean bDelete; CString *pError; };

static boolean CountOrDelete (void *pParam, TWalkEvent Event, const char *pRelative, const FILINFO *pInfo)
{
	TCount *p = (TCount *) pParam;
	CString Path;
	Path.Format ("SD:/%s", pRelative);
	if (Event == WalkFile)
	{
		p->nFiles++;
		p->nBytes += pInfo->fsize;
		if (p->bDelete)
		{
			if (pInfo->fattrib & AM_RDO) f_chmod (Path, 0, AM_RDO);
			if (f_unlink (Path) != FR_OK)
			{
				p->pError->Format ("Could not delete %s.", pRelative);
				return FALSE;
			}
		}
	}
	else if (Event == WalkFolderOut)
	{
		p->nFolders++;
		if (p->bDelete && f_unlink (Path) != FR_OK)
		{
			p->pError->Format ("Could not delete %s.", pRelative);
			return FALSE;
		}
	}
	return TRUE;
}

// The operations of the page and the plain page; the message for the person; what it counted (count, rm)
static boolean Operation (const char *pOp, const char *pDir, const char *pName, const char *pTo, CString *pMessage,
			  unsigned *pFiles, unsigned *pFolders, u64 *pBytes)
{
	CString Relative, Path, Text;
	*pFiles = *pFolders = 0;
	*pBytes = 0;
	if (strcmp (pOp, "mkdir") == 0)			// a path: every folder in it made, those there kept
	{
		char Part[FILES_PATH];
		const char *p = pName;
		CString Made = pDir;
		while (*p != '\0')
		{
			const char *pEnd = strchr (p, '/');
			const unsigned n = pEnd != 0 ? (unsigned) (pEnd - p) : strlen (p);
			if (n == 0 || n >= sizeof Part)
			{
				*pMessage = "That name can't be used.";
				return FALSE;
			}
			memcpy (Part, p, n);
			Part[n] = '\0';
			if (!ValidName (Part))
			{
				*pMessage = "That name can't be used.";
				return FALSE;
			}
			Join (Made, Part, &Relative);
			Made = Relative;
			Path.Format ("SD:/%s", (const char *) Made);
			if (Untouchable (Made))
			{
				pMessage->Format ("%s belongs to the Pi's start.", (const char *) Made);
				return FALSE;
			}
			const FRESULT Result = f_mkdir (Path);
			if (Result != FR_OK && Result != FR_EXIST)
			{
				pMessage->Format ("Could not make %s (fresult %d).", (const char *) Made, (int) Result);
				g_Files.nFailed++;
				return FALSE;
			}
			if (Result == FR_OK)
			{
				Text.Format ("made the folder %s/", (const char *) Made);
				Note (Text);
			}
			p = pEnd != 0 ? pEnd + 1 : p + n;
		}
		pMessage->Format ("Made the folder %s.", pName);
		ChangedIn (pDir);
		return TRUE;
	}
	if (!ValidName (pName))
	{
		*pMessage = "That name can't be used.";
		return FALSE;
	}
	Join (pDir, pName, &Relative);
	Path.Format ("SD:/%s", (const char *) Relative);
	FILINFO Info;
	if (f_stat (Path, &Info) != FR_OK || CRMFiles::Protection (Relative) == 3)
	{
		pMessage->Format ("%s is not there any more.", pName);
		return FALSE;
	}
	const boolean bFolder = (Info.fattrib & AM_DIR) != 0;
	if (strcmp (pOp, "count") == 0)
	{
		if (!bFolder)
		{
			*pFiles = 1;
			*pBytes = Info.fsize;
			return TRUE;
		}
		CString Error;
		TCount Count = {0, 0, 0, FALSE, &Error};
		if (!Walk (Relative, CountOrDelete, &Count, &Error))
		{
			*pMessage = Error;
			return FALSE;
		}
		*pFiles = Count.nFiles;
		*pFolders = Count.nFolders - 1;			// the folder itself not counted
		*pBytes = Count.nBytes;
		return TRUE;
	}
	if (strcmp (pOp, "play") == 0)			// the app starts it, in its own loop
	{
		boolean bKind = FALSE;
		const char *pDot = strrchr (pName, '.');
		for (const char *const *pp = s_App.pPlay; pp != 0 && *pp != 0 && pDot != 0; pp++)
		{
			bKind |= EqualNoCase (pDot, *pp);
		}
		if (!bKind || bFolder)
		{
			pMessage->Format ("%s can't start %s.", s_App.pTitle, pName);
			return FALSE;
		}
		strncpy (g_Files.PlayPath, Relative, FILES_PATH - 1);
		g_Files.PlayPath[FILES_PATH - 1] = '\0';
		g_Files.PlayMessage[0] = '\0';
		g_Files.nPlayResult = 0;
		g_Files.bPlay = TRUE;
		for (unsigned i = 0; i < 250 && g_Files.nPlayResult == 0; i++)
		{
			CScheduler::Get ()->MsSleep (20);
		}
		if (g_Files.nPlayResult <= 0)
		{
			g_Files.bPlay = FALSE;
			*pMessage = g_Files.nPlayResult < 0 && g_Files.PlayMessage[0] != '\0' ? g_Files.PlayMessage
				   : "The app didn't start it (busy in a tool?).";
			return FALSE;
		}
		Text.Format ("started %s", (const char *) Relative);
		Note (Text);
		pMessage->Format ("Started %s.", pName);
		return TRUE;
	}
	if (Untouchable (Relative))
	{
		pMessage->Format ("%s belongs to the Pi's start: never changed from here.", pName);
		return FALSE;
	}
	if (strcmp (pOp, "rm") == 0)
	{
		if (bFolder)
		{
			CString Error;
			TCount Count = {0, 0, 0, TRUE, &Error};
			const boolean bOK = Walk (Relative, CountOrDelete, &Count, &Error);
			*pFiles = Count.nFiles;
			*pFolders = Count.nFolders;
			*pBytes = Count.nBytes;
			g_Files.nDeleted += Count.nFiles + Count.nFolders;
			ChangedIn (pDir);
			if (!bOK)
			{
				*pMessage = Error;
				g_Files.nFailed++;
				Text.Format ("FAILED to delete all of %s/", (const char *) Relative);
				Note (Text);
				return FALSE;
			}
		}
		else
		{
			if (Info.fattrib & AM_RDO)
			{
				f_chmod (Path, 0, AM_RDO);
			}
			if (f_unlink (Path) != FR_OK)
			{
				pMessage->Format ("Could not delete %s.", pName);
				g_Files.nFailed++;
				return FALSE;
			}
			*pFiles = 1;
			g_Files.nDeleted++;
		}
		pMessage->Format ("Deleted %s.", pName);
		Text.Format ("deleted %s%s", (const char *) Relative, bFolder ? "/" : "");
		Note (Text);
		ChangedIn (pDir);
		return TRUE;
	}
	if (strcmp (pOp, "rename") == 0 || strcmp (pOp, "move") == 0)
	{
		const boolean bMove = pOp[0] == 'm';
		CString To, ToPath;
		if (bMove)
		{
			Join (pTo, pName, &To);			// pTo: the folder it goes into
		}
		else if (!ValidName (pTo))
		{
			*pMessage = "That name can't be used.";
			return FALSE;
		}
		else
		{
			Join (pDir, pTo, &To);
		}
		if (Untouchable (To))
		{
			pMessage->Format ("%s belongs to the Pi's start.", (const char *) To);
			return FALSE;
		}
		const unsigned nFrom = Relative.GetLength ();
		if (bFolder && strncmp (To, Relative, nFrom) == 0 && ((const char *) To)[nFrom] == '/')
		{
			*pMessage = "A folder can't go into itself.";
			return FALSE;
		}
		ToPath.Format ("SD:/%s", (const char *) To);
		FILINFO There;
		if (f_stat (ToPath, &There) == FR_OK && !(bMove == FALSE && EqualNoCase (pName, pTo)))
		{
			pMessage->Format ("%s is there already.", (const char *) To);
			return FALSE;
		}
		const FRESULT Result = f_rename (Path, ToPath);
		if (Result != FR_OK)
		{
			pMessage->Format ("Could not %s %s (fresult %d).", bMove ? "move" : "rename", pName, (int) Result);
			g_Files.nFailed++;
			return FALSE;
		}
		pMessage->Format (bMove ? "Moved %s." : "Renamed %s.", pName);
		Text.Format ("%s %s to %s", bMove ? "moved" : "renamed", (const char *) Relative, (const char *) To);
		Note (Text);
		ChangedIn (pDir);
		ChangedIn (To);
		return TRUE;
	}
	*pMessage = "Not an operation.";

	return FALSE;
}

static const char *ViewType (const char *pName)	// a preview's type, by the file's extension
{
	const char *pDot = strrchr (pName, '.');
	static const char *const Types[][2] = {{".png", "image/png"}, {".bmp", "image/bmp"}, {".jpg", "image/jpeg"},
		{".jpeg", "image/jpeg"}, {".gif", "image/gif"}, {".webp", "image/webp"}};
	for (unsigned i = 0; pDot != 0 && i < sizeof Types / sizeof Types[0]; i++)
	{
		if (EqualNoCase (pDot, Types[i][0])) return Types[i][1];
	}
	return "text/plain; charset=utf-8";
}

// The folder's entries as JSON, and its signature (the page asks for it every few seconds: the live list)
static void AppendList (TOut &O, const char *pDir, boolean bItems, u32 *pSignature, boolean *pFound)
{
	CString FolderPath;
	FolderPath.Format ("SD:/%s", pDir);
	FATFS_DIR Directory;
	FILINFO Info;
	u32 nHash = 2166136261u;
	*pFound = f_opendir (&Directory, FolderPath) == FR_OK;
	boolean bFirst = TRUE;
	while (*pFound && f_readdir (&Directory, &Info) == FR_OK && Info.fname[0] != '\0')
	{
		CString Entry;
		Join (pDir, Info.fname, &Entry);
		const unsigned nProtection = CRMFiles::Protection (Entry);
		if ((Info.fattrib & (AM_HID | AM_SYS)) || nProtection == 3)
		{
			continue;			// hidden, and the Wi-Fi keys
		}
		const u32 Mix[] = {(u32) Info.fsize, (u32) ((u64) Info.fsize >> 32), (u32) Info.fdate << 16 | Info.ftime};
		for (const char *p = Info.fname; *p != '\0'; p++) nHash = (nHash ^ (u8) *p) * 16777619u;
		for (u32 m : Mix) nHash = (nHash ^ m) * 16777619u;
		if (!bItems || O.n + 600 > O.nMax)	// a list too long for the answer: the first ones
		{
			continue;
		}
		Append (O, bFirst ? "{\"n\":" : ",{\"n\":");
		bFirst = FALSE;
		AppendJson (O, Info.fname);
		const boolean bDir = (Info.fattrib & AM_DIR) != 0;
		Append (O, bDir ? ",\"d\":1,\"s\":0" : ",\"d\":0,\"s\":");
		if (!bDir) AppendUnsigned (O, Info.fsize);
		if (Info.fdate > (1 << 5 | 1))		// after 1980-01-01, FAT's first day: else no date (written without a clock)
		{
			CString Date;
			Date.Format (",\"t\":\"%04u-%02u-%02u %02u:%02u\"", 1980 + (Info.fdate >> 9), Info.fdate >> 5 & 15,
				     Info.fdate & 31, Info.ftime >> 11, Info.ftime >> 5 & 63);
			Append (O, Date);
		}
		if (nProtection != 0 || Untouchable (Entry))
		{
			Append (O, ",\"p\":");
			AppendUnsigned (O, nProtection != 0 ? nProtection : 1);
		}
		AppendChar (O, '}');
	}
	if (*pFound)
	{
		f_closedir (&Directory);
	}
	*pSignature = nHash;
}

static void AppendFree (TOut &O)
{
	DWORD nFree = 0;
	FATFS *pFS = 0;
	if (f_getfree ("SD:", &nFree, &pFS) == FR_OK && pFS != 0)
	{
		Append (O, ",\"free\":");
		AppendUnsigned (O, (u64) nFree * pFS->csize * 512);
		Append (O, ",\"total\":");
		AppendUnsigned (O, (u64) (pFS->n_fatent - 2) * pFS->csize * 512);
	}
}

static u64 FreeBytes (void)
{
	DWORD nFree = 0;
	FATFS *pFS = 0;
	return f_getfree ("SD:", &nFree, &pFS) == FR_OK && pFS != 0 ? (u64) nFree * pFS->csize * 512 : ~0ULL;
}

static void AppendSignature (TOut &O, u32 nSignature)
{
	CString Hex;
	Hex.Format (",\"sig\":\"%08x\"", nSignature);
	Append (O, Hex);
}

static void JsonMessage (TOut &O, boolean bOK, const char *pMessage)
{
	Append (O, bOK ? "{\"ok\":1,\"msg\":" : "{\"ok\":0,\"msg\":");
	AppendJson (O, pMessage);
	AppendChar (O, '}');
}

static u32 s_Crc[256];			// CRC-32 (the ZIP's), its table made once

static void CrcInit (void)
{
	for (u32 i = 0; i < 256; i++)
	{
		u32 c = i;
		for (unsigned k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
		s_Crc[i] = c;
	}
}

static u32 Crc (u32 nCrc, const u8 *p, unsigned n)
{
	nCrc = ~nCrc;
	while (n-- > 0) nCrc = s_Crc[(nCrc ^ *p++) & 0xFF] ^ (nCrc >> 8);
	return ~nCrc;
}

/* ---------------------------------------------------------------- a browser's connection */

class CFilesConnection : public CTask
{
public:
	CFilesConnection (CSocket *pSocket);
	~CFilesConnection (void);

	void Run (void) override;

	static volatile unsigned s_nCount;

private:
	boolean Request (void);				// one request answered; FALSE: the connection ends
	boolean Route (void);

	// input: the request's lines, its body
	int Fill (unsigned nTimeoutUs);			// one segment more into m_pIn: its length; <= 0 none
	boolean ReadLine (char *pLine, unsigned nMax, unsigned nTimeoutUs);
	unsigned Avail (void) const;			// the body's bytes buffered
	boolean Need (unsigned n);			// at least n of the body's bytes buffered (FALSE: it ends first)
	void Consume (unsigned n);
	boolean ReadForm (char *pTo, unsigned nMax);	// a small body (a form) whole
	boolean Skip (void);				// a body nobody wants, read and dropped

	// output
	boolean Send (const void *p, unsigned n);
	boolean Header (unsigned nStatus, const char *pType, u64 nLength, const char *pExtra = 0);
	boolean Answer (unsigned nStatus, const char *pType, const void *p, unsigned n, const char *pExtra = 0);
	boolean AnswerOut (const TOut &O, const char *pType) { return Answer (200, pType, O.p, O.n); }

	// the routes
	boolean Static (const TFSWebFile &rFile);
	boolean Api (void);
	boolean Get (const char *pRelative, boolean bView);
	boolean Put (const char *pRelative, CString *pMessage);
	unsigned Multipart (const char *pDir, CString *pMessage);	// the files written
	boolean WriteBody (const char *pRelative, const char *pShown, u64 nLength, boolean bMultipart, CString *pMessage);
	boolean Zip (const char *pDir);
	boolean Plain (void);

	CSocket		*m_pSocket;
	u8		*m_pIn;
	unsigned	m_nInStart, m_nInEnd;
	u8		*m_pOut;
	// the request
	char		m_Method[8];
	char		m_Path[FILES_PATH * 3];
	char		m_Query[1024];
	char		m_Boundary[80];
	char		m_Match[48];		// If-None-Match
	u64		m_nLength;		// Content-Length (0: none)
	boolean		m_bForm, m_bMultipart;
	boolean		m_bClose;
	u64		m_nBodyLeft;		// the body's bytes not yet taken
};

volatile unsigned CFilesConnection::s_nCount = 0;

CFilesConnection::CFilesConnection (CSocket *pSocket)
:	m_pSocket (pSocket),
	m_pIn (new u8[IN_SIZE]),
	m_nInStart (0),
	m_nInEnd (0),
	m_pOut (new u8[OUT_SIZE])
{
	s_nCount++;
}

CFilesConnection::~CFilesConnection (void)		// by Circle's scheduler, once the task has ended
{
	delete m_pSocket;
	delete [] m_pOut;
	delete [] m_pIn;
}

void CFilesConnection::Run (void)
{
	if (m_pIn != 0 && m_pOut != 0)
	{
		while (Request ())
		{
		}
	}
	delete m_pSocket;		// the connection closed now, its slot given back (the buffers go with the task)
	m_pSocket = 0;
	s_nCount--;
}

int CFilesConnection::Fill (unsigned nTimeoutUs)
{
	if (m_nInStart == m_nInEnd)
	{
		m_nInStart = m_nInEnd = 0;
	}
	if (IN_SIZE - m_nInEnd < FRAME_BUFFER_SIZE)	// a segment needs the room: Circle drops what doesn't fit
	{
		memmove (m_pIn, m_pIn + m_nInStart, m_nInEnd - m_nInStart);
		m_nInEnd -= m_nInStart;
		m_nInStart = 0;
		if (IN_SIZE - m_nInEnd < FRAME_BUFFER_SIZE)
		{
			return -1;
		}
	}
	m_pSocket->SetOptionReceiveTimeout (nTimeoutUs);
	const int n = m_pSocket->Receive (m_pIn + m_nInEnd, IN_SIZE - m_nInEnd, 0);
	if (n > 0)
	{
		m_nInEnd += n;
	}
	return n;
}

boolean CFilesConnection::ReadLine (char *pLine, unsigned nMax, unsigned nTimeoutUs)
{
	for (;;)
	{
		for (unsigned i = m_nInStart; i < m_nInEnd; i++)
		{
			if (m_pIn[i] != '\n')
			{
				continue;
			}
			unsigned n = i - m_nInStart;
			if (n > 0 && m_pIn[i - 1] == '\r') n--;
			if (n >= nMax) n = nMax - 1;
			memcpy (pLine, m_pIn + m_nInStart, n);
			pLine[n] = '\0';
			m_nInStart = i + 1;
			return TRUE;
		}
		if (Fill (nTimeoutUs) <= 0)
		{
			return FALSE;
		}
	}
}

unsigned CFilesConnection::Avail (void) const
{
	const unsigned n = m_nInEnd - m_nInStart;
	return n < m_nBodyLeft ? n : (unsigned) m_nBodyLeft;
}

boolean CFilesConnection::Need (unsigned n)
{
	while (Avail () < n)
	{
		if (Avail () == m_nBodyLeft || Fill (BODY_US) <= 0)
		{
			return FALSE;
		}
	}
	return TRUE;
}

void CFilesConnection::Consume (unsigned n)
{
	m_nInStart += n;
	m_nBodyLeft -= n;
}

boolean CFilesConnection::ReadForm (char *pTo, unsigned nMax)
{
	if (m_nBodyLeft >= nMax || m_nBodyLeft > IN_SIZE - FRAME_BUFFER_SIZE || !Need ((unsigned) m_nBodyLeft))
	{
		pTo[0] = '\0';
		return FALSE;
	}
	const unsigned n = (unsigned) m_nBodyLeft;
	memcpy (pTo, m_pIn + m_nInStart, n);
	pTo[n] = '\0';
	Consume (n);
	return TRUE;
}

boolean CFilesConnection::Skip (void)
{
	while (m_nBodyLeft > 0)
	{
		if (Avail () == 0 && Fill (BODY_US) <= 0)
		{
			return FALSE;
		}
		Consume (Avail ());
	}
	return TRUE;
}

boolean CFilesConnection::Send (const void *p, unsigned n)
{
	return n == 0 || m_pSocket->Send (p, n, 0) == (int) n;
}

boolean CFilesConnection::Header (unsigned nStatus, const char *pType, u64 nLength, const char *pExtra)
{
	const char *pText =   nStatus == 200 ? "OK" : nStatus == 304 ? "Not Modified" : nStatus == 400 ? "Bad Request"
			    : nStatus == 404 ? "Not Found" : nStatus == 405 ? "Method Not Allowed"
			    : nStatus == 413 ? "Payload Too Large" : "Internal Server Error";
	CString Head;
	Head.Format ("HTTP/1.1 %u %s\r\nServer: RetroMetal\r\nContent-Type: %s\r\nContent-Length: %llu\r\n"
		     "Cache-Control: no-cache\r\n%sConnection: %s\r\n\r\n", nStatus, pText, pType, (unsigned long long) nLength,
		     pExtra != 0 ? pExtra : "", m_bClose ? "close" : "keep-alive");
	return Send ((const char *) Head, Head.GetLength ());
}

boolean CFilesConnection::Answer (unsigned nStatus, const char *pType, const void *p, unsigned n, const char *pExtra)
{
	return Header (nStatus, pType, n, pExtra) && (strcmp (m_Method, "HEAD") == 0 || Send (p, n));
}

boolean CFilesConnection::Request (void)
{
	char Line[1536];
	if (!ReadLine (Line, sizeof Line, IDLE_US))		// the next request, while the browser keeps the connection
	{
		return FALSE;
	}
	if (Line[0] == '\0' && !ReadLine (Line, sizeof Line, IDLE_US))
	{
		return FALSE;
	}
	// METHOD TARGET VERSION
	char *pTarget = strchr (Line, ' ');
	char *pVersion = pTarget != 0 ? strchr (pTarget + 1, ' ') : 0;
	if (pTarget == 0 || pVersion == 0 || pTarget - Line >= (int) sizeof m_Method)
	{
		m_bClose = TRUE;
		return FALSE;
	}
	*pTarget++ = '\0';
	*pVersion++ = '\0';
	strcpy (m_Method, Line);
	char *pQuery = strchr (pTarget, '?');
	if (pQuery != 0) *pQuery++ = '\0';
	strncpy (m_Path, pTarget, sizeof m_Path - 1);
	m_Path[sizeof m_Path - 1] = '\0';
	strncpy (m_Query, pQuery != 0 ? pQuery : "", sizeof m_Query - 1);
	m_Query[sizeof m_Query - 1] = '\0';
	m_bClose = strcmp (pVersion, "HTTP/1.1") != 0;
	m_nLength = 0;
	m_bForm = m_bMultipart = FALSE;
	m_Boundary[0] = m_Match[0] = '\0';
	// the headers (their names in any case)
	for (;;)
	{
		if (!ReadLine (Line, sizeof Line, BODY_US))
		{
			return FALSE;
		}
		if (Line[0] == '\0')
		{
			break;
		}
		char *pValue = strchr (Line, ':');
		if (pValue == 0) continue;
		*pValue++ = '\0';
		while (*pValue == ' ') pValue++;
		if (EqualNoCase (Line, "Content-Length"))
		{
			m_nLength = 0;
			for (const char *p = pValue; *p >= '0' && *p <= '9'; p++) m_nLength = m_nLength * 10 + (*p - '0');
		}
		else if (EqualNoCase (Line, "Content-Type"))
		{
			m_bForm = strncmp (pValue, "application/x-www-form-urlencoded", 33) == 0;
			const char *pBoundary = strstr (pValue, "boundary=");
			m_bMultipart = strncmp (pValue, "multipart/form-data", 19) == 0 && pBoundary != 0;
			if (m_bMultipart)
			{
				pBoundary += 9;
				if (*pBoundary == '"') pBoundary++;
				unsigned n = 0;
				while (pBoundary[n] != '\0' && pBoundary[n] != '"' && pBoundary[n] != ';' && n < sizeof m_Boundary - 1)
				{
					m_Boundary[n] = pBoundary[n];
					n++;
				}
				m_Boundary[n] = '\0';
			}
		}
		else if (EqualNoCase (Line, "Connection"))
		{
			if (EqualNoCase (pValue, "close")) m_bClose = TRUE;
			else if (EqualNoCase (pValue, "keep-alive")) m_bClose = FALSE;
		}
		else if (EqualNoCase (Line, "If-None-Match"))
		{
			strncpy (m_Match, pValue, sizeof m_Match - 1);
			m_Match[sizeof m_Match - 1] = '\0';
		}
	}
	m_nBodyLeft = m_nLength;
	boolean bOK = Route ();
	if (bOK && m_nBodyLeft > 0)				// a body not read: dropped if small, else the connection ends
	{
		bOK = m_nBodyLeft <= CHUNK && Skip ();
	}
	return bOK && !m_bClose;
}

boolean CFilesConnection::Route (void)
{
	// the page's files (fsweb.h); the page itself with the app's title and name
	for (const TFSWebFile &F : fsweb_files)
	{
		if (strcmp (m_Path, F.pPath) == 0 || (strcmp (m_Path, "/index.html") == 0 && strcmp (F.pPath, "/") == 0))
		{
			return Static (F);
		}
	}
	if (s_App.pIcon != 0 && strcmp (m_Path, "/icon.png") == 0)	// the app's own (the launcher's)
	{
		const TFSWebFile Icon = {"/icon.png", "image/png", s_App.pIcon, s_App.nIcon};
		return Static (Icon);
	}
	TOut O = {m_pOut, 0, OUT_SIZE};
	const boolean bApi = strncmp (m_Path, "/api/", 5) == 0;
	if (!g_Files.bOpen)
	{
		if (bApi)
		{
			JsonMessage (O, FALSE, "The file server is off: turn it on in NETWORK.");
			return AnswerOut (O, "application/json");
		}
		Append (O, "<!doctype html><meta charset=\"utf-8\"><title>");
		AppendHtml (O, s_App.pTitle);
		Append (O, "</title><body style=\"background:#131518;color:#d4d9e0;font:16px monospace;padding:20px\">"
			   "The file server is off. Turn it on in NETWORK.</body>");
		return AnswerOut (O, "text/html; charset=utf-8");
	}
	if (bApi)
	{
		return Api ();
	}
	if (strcmp (m_Path, "/plain") == 0)
	{
		return Plain ();
	}
	if (strncmp (m_Path, "/get/", 5) == 0 || strcmp (m_Path, "/zip") == 0)
	{
		char Pin[16], View[4];
		unsigned nWait;
		Param (m_Query, "pin", Pin, sizeof Pin);
		if (PinRefused (Pin, &nWait) != 0)
		{
			Append (O, "The PIN shown on the TV is needed: open the page again.");
			return Answer (400, "text/plain; charset=utf-8", O.p, O.n);
		}
		char Decoded[FILES_PATH], Path[FILES_PATH];
		if (m_Path[1] == 'z')
		{
			Param (m_Query, "dir", Decoded, sizeof Decoded);
			if (!SafePath (Decoded, Path, sizeof Path)) return Answer (400, "text/plain", "", 0);
			return Zip (Path);
		}
		Decode (m_Path + 5, Decoded, sizeof Decoded, FALSE);
		if (!SafePath (Decoded, Path, sizeof Path) || CRMFiles::Protection (Path) == 3)
		{
			return Answer (400, "text/plain", "", 0);
		}
		return Get (Path, Param (m_Query, "view", View, sizeof View));
	}
	Append (O, "Not here.");
	return Answer (404, "text/plain", O.p, O.n);
}

boolean CFilesConnection::Static (const TFSWebFile &rFile)
{
	CString ETag, Extra;
	ETag.Format ("\"%s\"", RM_BUILD);			// a new kernel: new files
	if (strcmp (rFile.pPath, "/") != 0 && strcmp (m_Match, ETag) == 0)
	{
		return Header (304, rFile.pType, 0);
	}
	Extra.Format ("ETag: %s\r\n", (const char *) ETag);
	if (strcmp (rFile.pPath, "/") != 0)
	{
		return Answer (200, rFile.pType, rFile.pData, rFile.nSize, Extra);
	}
	TOut O = {m_pOut, 0, OUT_SIZE};
	for (unsigned i = 0; i < rFile.nSize; i++)
	{
		if (rFile.pData[i] == '@' && i + 7 <= rFile.nSize && memcmp (rFile.pData + i, "@TITLE@", 7) == 0)
		{
			AppendHtml (O, s_App.pTitle);
			i += 6;
		}
		else if (rFile.pData[i] == '@' && i + 6 <= rFile.nSize && memcmp (rFile.pData + i, "@NAME@", 6) == 0)
		{
			AppendHtml (O, s_App.pName);
			i += 5;
		}
		else
		{
			AppendChar (O, (char) rFile.pData[i]);
		}
	}
	return AnswerOut (O, rFile.pType);
}

boolean CFilesConnection::Api (void)
{
	TOut O = {m_pOut, 0, OUT_SIZE};
	static const char Json[] = "application/json";
	if (strcmp (m_Path, "/api/info") == 0)		// no PIN: who serves, what it can do
	{
		const rmlook_deco_t &D = s_App.pDeco != 0 ? *s_App.pDeco : s_NoDeco;
		static const char *const Styles[] = {"none", "slanted", "vertical", "chips", "icon"};
		Append (O, "{\"name\":");
		AppendJson (O, s_App.pName);
		Append (O, ",\"title\":");
		AppendJson (O, s_App.pTitle);
		Append (O, ",\"deco\":{\"style\":\"");
		Append (O, D.style >= 0 && D.style <= 4 ? Styles[D.style] : "none");
		Append (O, "\",\"c\":[");
		for (int i = 0; i < D.count && i < 8 && D.style != RMLOOK_DECO_ICON; i++)
		{
			CString Colour;
			Colour.Format ("%s\"#%06x\"", i > 0 ? "," : "", (unsigned) (D.colour[i] & 0xFFFFFF));
			Append (O, Colour);
		}
		Append (O, "]},\"board\":");
		AppendJson (O, CMachineInfo::Get ()->GetMachineName ());
		Append (O, ",\"version\":");
		CString Version;
		Version.Format ("%s%s(build %s)", s_App.pVersion != 0 ? s_App.pVersion : "", s_App.pVersion != 0 ? " " : "", RM_BUILD);
		AppendJson (O, Version);
		Append (O, ",\"play\":[");
		for (const char *const *pp = s_App.pPlay; pp != 0 && *pp != 0; pp++)
		{
			if (pp != s_App.pPlay) AppendChar (O, ',');
			AppendJson (O, *pp);
		}
		Append (O, "],\"pin\":");
		Append (O, g_Files.Pin[0] != '\0' ? "true" : "false");
		Append (O, ",\"up\":4294967295,\"down\":0,\"zip\":true}");	// FAT32's largest file; no limit down
		return AnswerOut (O, Json);
	}

	// the rest asks for the PIN: in the query, or in a form's body
	char Form[2048] = "";
	if (m_bForm && strcmp (m_Method, "POST") == 0 && !ReadForm (Form, sizeof Form))
	{
		JsonMessage (O, FALSE, "The form is too long.");
		m_bClose = TRUE;
		return AnswerOut (O, Json);
	}
	char Pin[16];
	if (!Param (m_Query, "pin", Pin, sizeof Pin))
	{
		Param (Form, "pin", Pin, sizeof Pin);
	}
	unsigned nWait;
	const char *pRefused = PinRefused (Pin, &nWait);
	if (pRefused != 0)
	{
		Append (O, "{\"pin\":\"");
		Append (O, pRefused);
		Append (O, "\",\"s\":");
		AppendUnsigned (O, nWait);
		AppendChar (O, '}');
		m_bClose = m_nBodyLeft > CHUNK;			// an upload refused: not read
		return AnswerOut (O, Json);
	}

	char Decoded[FILES_PATH], Dir[FILES_PATH];
	if (!Param (m_Query, "dir", Decoded, sizeof Decoded))
	{
		Param (Form, "dir", Decoded, sizeof Decoded);
	}
	if (!SafePath (Decoded, Dir, sizeof Dir))
	{
		JsonMessage (O, FALSE, "That folder can't be used.");
		return AnswerOut (O, Json);
	}

	if (strcmp (m_Path, "/api/list") == 0)
	{
		u32 nSignature;
		boolean bFound;
		Append (O, "{\"ok\":1,\"dir\":");
		AppendJson (O, Dir);
		Append (O, ",\"items\":[");
		AppendList (O, Dir, TRUE, &nSignature, &bFound);
		AppendChar (O, ']');
		AppendSignature (O, nSignature);
		AppendFree (O);
		AppendChar (O, '}');
		if (!bFound)
		{
			O.n = 0;
			JsonMessage (O, FALSE, "No such folder.");
		}
	}
	else if (strcmp (m_Path, "/api/state") == 0)
	{
		u32 nSignature;
		boolean bFound;
		TOut None = {m_pOut, 0, 0};
		AppendList (None, Dir, FALSE, &nSignature, &bFound);
		Append (O, "{\"ok\":1,\"changes\":");
		AppendUnsigned (O, g_Files.nChanges);
		AppendSignature (O, nSignature);
		Append (O, ",\"now\":");
		AppendJson (O, g_Files.Now);
		Append (O, ",\"recent\":[");
		for (unsigned i = 0; i < g_Files.nRecent; i++)
		{
			if (i > 0) AppendChar (O, ',');
			AppendJson (O, g_Files.Recent[i]);
		}
		CString Counts;
		Counts.Format ("],\"written\":%u,\"read\":%u,\"deleted\":%u,\"failed\":%u}", g_Files.nWritten, g_Files.nRead,
			       g_Files.nDeleted, g_Files.nFailed);
		Append (O, Counts);
	}
	else if (strcmp (m_Path, "/api/op") == 0)
	{
		char Op[16], Name[FILES_PATH], To[FILES_PATH], ToSafe[FILES_PATH];
		Param (Form, "op", Op, sizeof Op);
		Param (Form, "name", Name, sizeof Name);
		Param (Form, "to", To, sizeof To);
		CString Message;
		unsigned nFiles = 0, nFolders = 0;
		u64 nBytes = 0;
		boolean bOK;
		if (strcmp (Op, "move") == 0 && !SafePath (To, ToSafe, sizeof ToSafe))
		{
			Message = "That folder can't be used.";
			bOK = FALSE;
		}
		else
		{
			bOK = Operation (Op, Dir, Name, strcmp (Op, "move") == 0 ? ToSafe : To, &Message, &nFiles, &nFolders, &nBytes);
		}
		JsonMessage (O, bOK, Message);
		if (bOK && strcmp (Op, "count") == 0)
		{
			O.n--;					// the counts in the same object
			CString Counts;
			Counts.Format (",\"files\":%u,\"folders\":%u,\"bytes\":", nFiles, nFolders);
			Append (O, Counts);
			AppendUnsigned (O, nBytes);
			AppendChar (O, '}');
		}
	}
	else if (strcmp (m_Path, "/api/put") == 0 && strcmp (m_Method, "PUT") == 0)
	{
		char File[FILES_PATH], Safe[FILES_PATH];
		Param (m_Query, "path", File, sizeof File);
		CString Message;
		const boolean bOK = SafePath (File, Safe, sizeof Safe) && Put (Safe, &Message);
		if (Message.GetLength () == 0) Message = "That name can't be used.";
		JsonMessage (O, bOK, Message);
		if (!bOK && m_nBodyLeft > CHUNK) m_bClose = TRUE;
	}
	else if (strcmp (m_Path, "/api/up") == 0 && m_bMultipart)
	{
		CString Message;
		const unsigned nFiles = Multipart (Dir, &Message);
		JsonMessage (O, nFiles != 0, Message.GetLength () != 0 ? (const char *) Message : "Nothing written.");
	}
	else
	{
		JsonMessage (O, FALSE, "Not a request.");
	}
	return AnswerOut (O, Json);
}

// A file streamed to the browser in pieces; a download with its name (Content-Disposition), a preview with its type
boolean CFilesConnection::Get (const char *pRelative, boolean bView)
{
	CString Path, Text;
	Path.Format ("SD:/%s", pRelative);
	FIL File;
	FILINFO Info;
	if (f_stat (Path, &Info) != FR_OK || (Info.fattrib & AM_DIR) || f_open (&File, Path, FA_READ) != FR_OK)
	{
		return Answer (404, "text/plain", "Not on the card.", 16);
	}
	CString Extra;
	if (!bView)			// the name: ASCII for old browsers, UTF-8 for the rest (RFC 6266)
	{
		const char *pBase = strrchr (pRelative, '/');
		pBase = pBase != 0 ? pBase + 1 : pRelative;
		CString Ascii;
		for (const char *p = pBase; *p != '\0'; p++)
		{
			const char c[2] = {(u8) *p < 0x80 && *p != '"' && *p != '\\' ? *p : '_', '\0'};
			Ascii.Append (c);
		}
		u8 Url[FILES_PATH * 3];
		TOut U = {Url, 0, sizeof Url - 1};
		AppendUrl (U, pBase);
		Url[U.n] = '\0';
		Extra.Format ("Content-Disposition: attachment; filename=\"%s\"; filename*=UTF-8''%s\r\n", (const char *) Ascii,
			      (const char *) Url);
	}
	if (!Header (200, bView ? ViewType (pRelative) : "application/octet-stream", f_size (&File), Extra))
	{
		f_close (&File);
		return FALSE;
	}
	if (strcmp (m_Method, "HEAD") == 0)
	{
		f_close (&File);
		return TRUE;
	}
	Text.Format ("sending %s", pRelative);
	if (!bView) Now (Text);
	boolean bOK = TRUE;
	for (FSIZE_t nLeft = f_size (&File); nLeft > 0 && bOK; )
	{
		UINT nRead = 0;
		const UINT nWant = nLeft < CHUNK ? (UINT) nLeft : CHUNK;
		bOK = f_read (&File, m_pOut, nWant, &nRead) == FR_OK && nRead == nWant && Send (m_pOut, nRead);
		nLeft -= nRead;
	}
	f_close (&File);
	if (!bView)
	{
		Now ("");
		CString Size;
		FormatSize (Info.fsize, &Size);
		Text.Format (bOK ? "read %s: %s" : "FAILED to send %s (%s)", pRelative, (const char *) Size);
		bOK ? g_Files.nRead++ : g_Files.nFailed++;
		Note (Text);
	}
	return bOK;
}

// A file's bytes (the request's body, raw) streamed to the card: written beside its name as .part, put in place whole
boolean CFilesConnection::Put (const char *pRelative, CString *pMessage)
{
	const char *pBase = strrchr (pRelative, '/');
	pBase = pBase != 0 ? pBase + 1 : pRelative;
	if (!ValidName (pBase))
	{
		*pMessage = "That name can't be used.";
		return FALSE;
	}
	return WriteBody (pRelative, pBase, m_nBodyLeft, FALSE, pMessage);
}

// The bytes of a file to the card, from the body: all of it (raw), or up to the multipart's next delimiter. Counted,
// noted, the TV told how far it is
boolean CFilesConnection::WriteBody (const char *pRelative, const char *pShown, u64 nLength, boolean bMultipart,
				     CString *pMessage)
{
	CString Path, Part, Size, Text;
	if (Untouchable (pRelative))
	{
		pMessage->Format ("%s belongs to the Pi's start: not written from here.", pRelative);
		g_Files.nFailed++;
		return FALSE;
	}
	if (!bMultipart && nLength + CHUNK > FreeBytes ())
	{
		pMessage->Format ("The card has no room for %s.", pShown);
		g_Files.nFailed++;
		return FALSE;
	}
	Path.Format ("SD:/%s", pRelative);
	Part.Format ("%s.part", (const char *) Path);
	FIL File;
	if (f_open (&File, Part, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
	{
		pMessage->Format ("Could not write %s (its folder?).", pShown);
		g_Files.nFailed++;
		return FALSE;
	}
	// the delimiter that ends a multipart's file
	char Delimiter[sizeof m_Boundary + 4];
	unsigned nDelimiter = 0;
	if (bMultipart)
	{
		strcpy (Delimiter, "\r\n--");
		strcat (Delimiter, m_Boundary);
		nDelimiter = strlen (Delimiter);
	}
	u64 nWritten = 0, nNextNote = 0;
	unsigned nChunk = 0;
	boolean bOK = TRUE, bEnd = FALSE;
	while (bOK && !bEnd)
	{
		if (Avail () == 0 && !Need (1))
		{
			bOK = bMultipart ? FALSE : m_nBodyLeft == 0;	// raw: the whole body; multipart: its delimiter
			bEnd = TRUE;
			break;
		}
		unsigned nTake = Avail ();
		if (bMultipart)
		{
			const u8 *p = m_pIn + m_nInStart;
			unsigned k = 0;
			for (; k + nDelimiter <= nTake; k++)
			{
				if (p[k] == '\r' && memcmp (p + k, Delimiter, nDelimiter) == 0) break;
			}
			if (k + nDelimiter <= nTake)
			{
				nTake = k;			// the file's last bytes, then the delimiter
				bEnd = TRUE;
			}
			else
			{
				// a delimiter may begin in the last bytes: kept for the next segment
				nTake = nTake >= nDelimiter ? nTake - (nDelimiter - 1) : 0;
				if (nTake == 0)
				{
					if (!Need (Avail () + 1)) { bOK = FALSE; break; }
					continue;
				}
			}
		}
		while (nTake > 0 && bOK)
		{
			const unsigned n = nTake < CHUNK - nChunk ? nTake : CHUNK - nChunk;
			memcpy (m_pOut + nChunk, m_pIn + m_nInStart, n);
			Consume (n);
			nTake -= n;
			nChunk += n;
			if (nChunk == CHUNK)
			{
				UINT nDone = 0;
				bOK = f_write (&File, m_pOut, nChunk, &nDone) == FR_OK && nDone == nChunk;
				nWritten += nChunk;
				nChunk = 0;
				if (nWritten >= nNextNote)	// the TV: how far
				{
					CString Done;
					FormatSize (nWritten, &Done);
					if (nLength != 0 && !bMultipart)
					{
						FormatSize (nLength, &Size);
						Text.Format ("writing %s: %s of %s", pRelative, (const char *) Done, (const char *) Size);
					}
					else
					{
						Text.Format ("writing %s: %s", pRelative, (const char *) Done);
					}
					Now (Text);
					nNextNote = nWritten + 1024 * 1024;
				}
			}
		}
		if (bEnd && bMultipart)
		{
			Consume (nDelimiter);
		}
		if (!bMultipart && m_nBodyLeft == 0)
		{
			bEnd = TRUE;
		}
	}
	if (bOK && nChunk > 0)
	{
		UINT nDone = 0;
		bOK = f_write (&File, m_pOut, nChunk, &nDone) == FR_OK && nDone == nChunk;
		nWritten += nChunk;
	}
	bOK = f_close (&File) == FR_OK && bOK;
	if (bOK)
	{
		FILINFO Old;
		if (f_stat (Path, &Old) == FR_OK && (Old.fattrib & AM_RDO))
		{
			f_chmod (Path, 0, AM_RDO);
		}
		f_unlink (Path);
		bOK = f_rename (Part, Path) == FR_OK;
	}
	else
	{
		f_unlink (Part);
	}
	Now ("");
	FormatSize (nWritten, &Size);
	if (!bOK)
	{
		pMessage->Format ("Could not write %s (the card full, or the connection broke).", pShown);
		g_Files.nFailed++;
		Text.Format ("FAILED to write %s", pRelative);
		Note (Text);
		return FALSE;
	}
	g_Files.nWritten++;
	Text.Format ("wrote %s: %s", pRelative, (const char *) Size);
	Note (Text);
	CLogger::Get ()->Write (From, LogNotice, "%s", (const char *) Text);
	pMessage->Format ("Wrote %s (%s).", pShown, (const char *) Size);
	const char *pSlash = strrchr (pRelative, '/');
	CString Dir;
	if (pSlash != 0)
	{
		Dir = pRelative;
		((char *) (const char *) Dir)[pSlash - pRelative] = '\0';
	}
	ChangedIn (Dir);
	return TRUE;
}

// A multipart body (the plain page's form, several files): each file streamed to the card as it comes
unsigned CFilesConnection::Multipart (const char *pDir, CString *pMessage)
{
	unsigned nFiles = 0;
	const unsigned nBoundary = strlen (m_Boundary);
	// the first boundary: "--" and the boundary, at the body's start
	if (nBoundary == 0 || !Need (nBoundary + 2) || m_pIn[m_nInStart] != '-' || m_pIn[m_nInStart + 1] != '-'
	    || memcmp (m_pIn + m_nInStart + 2, m_Boundary, nBoundary) != 0)
	{
		*pMessage = "Not a form the server knows.";
		m_bClose = TRUE;
		return 0;
	}
	Consume (nBoundary + 2);
	for (;;)
	{
		// after a boundary: "--" ends the body, CRLF begins a part's headers
		if (!Need (2) || (m_pIn[m_nInStart] == '-' && m_pIn[m_nInStart + 1] == '-'))
		{
			break;
		}
		Consume (2);
		char Name[FILES_PATH] = "";
		for (;;)					// the part's headers
		{
			unsigned k = 0;
			for (;;)
			{
				const unsigned nAvail = Avail ();
				for (k = 0; k + 1 < nAvail && !(m_pIn[m_nInStart + k] == '\r' && m_pIn[m_nInStart + k + 1] == '\n'); k++)
				{
				}
				if (k + 1 < nAvail) break;
				if (nAvail > 2048 || !Need (nAvail + 1))
				{
					m_bClose = TRUE;
					return nFiles;
				}
			}
			if (k == 0)
			{
				Consume (2);
				break;
			}
			char Line[1024];
			const unsigned n = k < sizeof Line - 1 ? k : sizeof Line - 1;
			memcpy (Line, m_pIn + m_nInStart, n);
			Line[n] = '\0';
			Consume (k + 2);
			// Content-Disposition: form-data; name="file"; filename="Shinobi (USA, Europe).sms"
			const char *p = strstr (Line, "filename=\"");
			if (p != 0)
			{
				p += 10;
				unsigned m = 0;
				while (*p != '\0' && *p != '"' && m < sizeof Name - 1) Name[m++] = *p++;
				Name[m] = '\0';
				Utf8ToOem (Name);
			}
		}
		const char *pBase = Name;			// some browsers send a path
		for (const char *q = Name; *q != '\0'; q++)
		{
			if (*q == '/' || *q == '\\') pBase = q + 1;
		}
		CString Relative, Message;
		Join (pDir, pBase, &Relative);
		if (ValidName (pBase))
		{
			if (WriteBody (Relative, pBase, 0, TRUE, &Message))
			{
				nFiles++;
				*pMessage = Message;
			}
			else
			{
				*pMessage = Message;
				if (m_nBodyLeft == 0 || m_bClose) break;
			}
		}
		else
		{
			// a field or an empty file input: its value up to the delimiter, dropped
			CString Dropped;
			char Delimiter[sizeof m_Boundary + 4];
			strcpy (Delimiter, "\r\n--");
			strcat (Delimiter, m_Boundary);
			const unsigned nDelimiter = strlen (Delimiter);
			boolean bFound = FALSE;
			while (!bFound)
			{
				const unsigned nAvail = Avail ();
				unsigned k = 0;
				for (; k + nDelimiter <= nAvail; k++)
				{
					if (memcmp (m_pIn + m_nInStart + k, Delimiter, nDelimiter) == 0) { bFound = TRUE; break; }
				}
				if (bFound) { Consume (k + nDelimiter); break; }
				Consume (nAvail >= nDelimiter ? nAvail - (nDelimiter - 1) : 0);
				if (!Need (Avail () + 1)) { m_bClose = TRUE; return nFiles; }
			}
		}
	}
	if (nFiles > 1)
	{
		pMessage->Format ("Wrote %u files.", nFiles);
	}
	return nFiles;
}

// The entries named in the folder (folders with what is in them) as one ZIP, stored, streamed: its length known first
// (the browser shows how far), each file's CRC after its bytes (a data descriptor), names in UTF-8
struct TZipEntry
{
	u32	nName;			// in the names' room
	u16	nNameLength;
	u16	bFolder;
	u32	nSize, nCrc, nOffset;
	u16	nTime, nDate;
};

struct TZipList
{
	TZipEntry	*pEntries;
	unsigned	nEntries;
	char		*pNames;
	unsigned	nNames;
	unsigned	nSkip;		// the folder's path and its slash, left out of every name
	u64		nTotal;
	boolean		bFull;
};

static boolean ZipAdd (void *pParam, TWalkEvent Event, const char *pRelative, const FILINFO *pInfo)
{
	TZipList *p = (TZipList *) pParam;
	if (Event == WalkFolderOut || CRMFiles::Protection (pRelative) == 3 || (pInfo->fattrib & (AM_HID | AM_SYS)))
	{
		return TRUE;
	}
	if (p->nEntries >= ZIP_ENTRIES || (u64) pInfo->fsize >= 0xFFFFFFFFULL)
	{
		p->bFull = TRUE;
		return FALSE;
	}
	TOut O = {(u8 *) p->pNames + p->nNames, 0, ZIP_NAMES - p->nNames - 2};
	for (const char *s = pRelative + p->nSkip; *s != '\0'; s++) AppendOem (O, (u8) *s);
	if (Event == WalkFolderIn) AppendChar (O, '/');
	if (O.n >= O.nMax || O.n > 0xFFFF)
	{
		p->bFull = TRUE;
		return FALSE;
	}
	TZipEntry &E = p->pEntries[p->nEntries++];
	E.nName = p->nNames;
	E.nNameLength = (u16) O.n;
	E.bFolder = Event == WalkFolderIn;
	E.nSize = E.bFolder ? 0 : (u32) pInfo->fsize;
	E.nCrc = 0;
	E.nTime = pInfo->ftime;
	E.nDate = pInfo->fdate;
	p->nNames += O.n;
	p->nTotal += 30 + O.n + E.nSize + (E.bFolder ? 0 : 16) + 46 + O.n;
	return TRUE;
}

static void Put16 (u8 *p, unsigned n) { p[0] = (u8) n; p[1] = (u8) (n >> 8); }
static void Put32 (u8 *p, u32 n) { Put16 (p, n & 0xFFFF); Put16 (p + 2, n >> 16); }

boolean CFilesConnection::Zip (const char *pDir)
{
	TZipList L = {new TZipEntry[ZIP_ENTRIES], 0, new char[ZIP_NAMES], 0, 0, 22, FALSE};
	TOut O = {m_pOut, 0, OUT_SIZE};
	boolean bOK = L.pEntries != 0 && L.pNames != 0;
	CString Error, ZipName;
	// the entries: each name in the query (n=...), a folder walked
	unsigned nNamed = 0;
	for (const char *p = m_Query; bOK && p != 0 && *p != '\0'; )
	{
		if (strncmp (p, "n=", 2) == 0)
		{
			char Name[FILES_PATH];
			Decode (p + 2, Name, sizeof Name);
			CString Relative, Path;
			Join (pDir, Name, &Relative);
			Path.Format ("SD:/%s", (const char *) Relative);
			FILINFO Info;
			if (!ValidName (Name) || f_stat (Path, &Info) != FR_OK || CRMFiles::Protection (Relative) == 3)
			{
				Error.Format ("%s is not there any more.", Name);
				bOK = FALSE;
				break;
			}
			L.nSkip = pDir[0] != '\0' ? strlen (pDir) + 1 : 0;
			if (nNamed++ == 0) ZipName = Name;
			if (Info.fattrib & AM_DIR)
			{
				CString WalkError;
				if (!Walk (Relative, ZipAdd, &L, &WalkError))
				{
					Error = L.bFull ? "Too much for one ZIP: download it in parts." : (const char *) WalkError;
					bOK = FALSE;
				}
			}
			else if (!ZipAdd (&L, WalkFile, Relative, &Info))
			{
				Error = "Too much for one ZIP: download it in parts.";
				bOK = FALSE;
			}
		}
		p = strchr (p, '&');
		if (p != 0) p++;
	}
	if (bOK && (L.nEntries == 0 || L.nTotal >= 0xFFFFFFFFULL))
	{
		Error = L.nEntries == 0 ? "Nothing to put in a ZIP." : "Over 4 GB: too much for one ZIP; download it in parts.";
		bOK = FALSE;
	}
	if (!bOK)
	{
		delete [] L.pNames;
		delete [] L.pEntries;
		Append (O, "<!doctype html><meta charset=\"utf-8\"><body style=\"background:#131518;color:#f0b030;"
			   "font:16px monospace;padding:20px\">");
		AppendHtml (O, Error.GetLength () != 0 ? (const char *) Error : "The ZIP could not be made.");
		Append (O, "</body>");
		return AnswerOut (O, "text/html; charset=utf-8");
	}
	// the answer's header, the ZIP's name the first entry's (or the folder's, for several)
	if (nNamed > 1)
	{
		const char *pLast = strrchr (pDir, '/');
		ZipName = pDir[0] == '\0' ? "card" : pLast != 0 ? pLast + 1 : pDir;
	}
	u8 Url[FILES_PATH * 3];
	TOut U = {Url, 0, sizeof Url - 1};
	AppendUrl (U, ZipName);
	Url[U.n] = '\0';
	CString Extra, Text;
	Extra.Format ("Content-Disposition: attachment; filename=\"files.zip\"; filename*=UTF-8''%s.zip\r\n", (const char *) Url);
	if (s_Crc[1] == 0) CrcInit ();
	bOK = Header (200, "application/zip", L.nTotal, Extra);
	Text.Format ("sending %s as a ZIP", (const char *) ZipName);
	Now (Text);
	// each entry: its local header, its bytes, its descriptor (files); written through m_pOut in pieces
	u32 nOffset = 0;
	unsigned nBuffered = 0;
	auto Flush = [&] () { bOK = bOK && Send (m_pOut, nBuffered); nBuffered = 0; };
	for (unsigned i = 0; i < L.nEntries && bOK; i++)
	{
		TZipEntry &E = L.pEntries[i];
		E.nOffset = nOffset;
		if (nBuffered + 30 + E.nNameLength > OUT_SIZE) Flush ();
		u8 *h = m_pOut + nBuffered;
		Put32 (h, 0x04034B50);
		Put16 (h + 4, 20);
		Put16 (h + 6, (E.bFolder ? 0 : 0x0008) | 0x0800);	// the sizes after, names in UTF-8
		Put16 (h + 8, 0);
		Put16 (h + 10, E.nTime);
		Put16 (h + 12, E.nDate);
		Put32 (h + 14, 0);
		Put32 (h + 18, E.nSize);
		Put32 (h + 22, E.nSize);
		Put16 (h + 26, E.nNameLength);
		Put16 (h + 28, 0);
		memcpy (h + 30, L.pNames + E.nName, E.nNameLength);
		nBuffered += 30 + E.nNameLength;
		nOffset += 30 + E.nNameLength;
		if (E.bFolder)
		{
			continue;
		}
		CString Path;
		u8 Name[FILES_PATH];			// the card's name again: the path given to Walk, rebuilt from UTF-8
		(void) Name;
		// the file's path on the card: the folder, then the entry's name back in the card's code page
		char Oem[FILES_PATH * 2];
		memcpy (Oem, L.pNames + E.nName, E.nNameLength);
		Oem[E.nNameLength] = '\0';
		Utf8ToOem (Oem);
		CString Relative;
		Join (pDir, Oem, &Relative);
		Path.Format ("SD:/%s", (const char *) Relative);
		FIL File;
		u32 nCrc = 0, nLeft = E.nSize;
		if (f_open (&File, Path, FA_READ) != FR_OK)
		{
			bOK = FALSE;
			break;
		}
		while (nLeft > 0 && bOK)
		{
			if (nBuffered + CHUNK > OUT_SIZE) Flush ();
			const UINT nWant = nLeft < CHUNK ? nLeft : CHUNK;
			UINT nRead = 0;
			bOK = bOK && f_read (&File, m_pOut + nBuffered, nWant, &nRead) == FR_OK && nRead == nWant;
			nCrc = Crc (nCrc, m_pOut + nBuffered, nRead);
			nBuffered += nRead;
			nLeft -= nRead;
		}
		f_close (&File);
		E.nCrc = nCrc;
		if (nBuffered + 16 > OUT_SIZE) Flush ();
		u8 *d = m_pOut + nBuffered;
		Put32 (d, 0x08074B50);
		Put32 (d + 4, nCrc);
		Put32 (d + 8, E.nSize);
		Put32 (d + 12, E.nSize);
		nBuffered += 16;
		nOffset += E.nSize + 16;
	}
	// the central directory and its end
	const u32 nCentral = nOffset;
	for (unsigned i = 0; i < L.nEntries && bOK; i++)
	{
		const TZipEntry &E = L.pEntries[i];
		if (nBuffered + 46 + E.nNameLength > OUT_SIZE) Flush ();
		u8 *c = m_pOut + nBuffered;
		Put32 (c, 0x02014B50);
		Put16 (c + 4, 20);
		Put16 (c + 6, 20);
		Put16 (c + 8, (E.bFolder ? 0 : 0x0008) | 0x0800);
		Put16 (c + 10, 0);
		Put16 (c + 12, E.nTime);
		Put16 (c + 14, E.nDate);
		Put32 (c + 16, E.nCrc);
		Put32 (c + 20, E.nSize);
		Put32 (c + 24, E.nSize);
		Put16 (c + 28, E.nNameLength);
		Put16 (c + 30, 0);
		Put16 (c + 32, 0);
		Put16 (c + 34, 0);
		Put16 (c + 36, 0);
		Put32 (c + 38, E.bFolder ? 0x10 : 0);
		Put32 (c + 42, E.nOffset);
		memcpy (c + 46, L.pNames + E.nName, E.nNameLength);
		nBuffered += 46 + E.nNameLength;
		nOffset += 46 + E.nNameLength;
	}
	if (bOK)
	{
		if (nBuffered + 22 > OUT_SIZE) Flush ();
		u8 *e = m_pOut + nBuffered;
		Put32 (e, 0x06054B50);
		Put16 (e + 4, 0);
		Put16 (e + 6, 0);
		Put16 (e + 8, L.nEntries);
		Put16 (e + 10, L.nEntries);
		Put32 (e + 12, nOffset - nCentral);
		Put32 (e + 16, nCentral);
		Put16 (e + 20, 0);
		nBuffered += 22;
		Flush ();
	}
	Now ("");
	Text.Format (bOK ? "read %s as a ZIP: %u entries" : "FAILED to send %s as a ZIP", (const char *) ZipName, L.nEntries);
	bOK ? g_Files.nRead++ : g_Files.nFailed++;
	Note (Text);
	delete [] L.pNames;
	delete [] L.pEntries;
	return bOK;
}

// ---- the plain page: no script (in rmlook's colours), forms and links
boolean CFilesConnection::Plain (void)
{
	TOut O = {m_pOut, 0, OUT_SIZE};
	static const char Head[] =
		"<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"color-scheme\" content=\"dark\">"
		"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><style>"
		"html,body{background:#131518;color:#d4d9e0;font:16px ui-monospace,monospace;margin:0}"
		"body{max-width:62em;margin:0 auto;padding:0 1em 1em}h1{font-size:1.4em;font-weight:normal;margin:0 -1em .6em;"
		"padding:.45em 1em;background:#23272d;color:#e8ecf0;border-bottom:2px solid #1fb8e8}.path{color:#7c848e}"
		"table{border-collapse:collapse;width:100%;margin:.8em 0}td{padding:.3em .5em}tr:nth-child(even) td{background:#181b1f}"
		"td.s{text-align:right;white-space:nowrap;color:#7c848e}td.a{text-align:right;width:1%}a{color:#1fb8e8;"
		"text-decoration:none}b{color:#f0b030;font-weight:normal}.msg{background:#1a1d22;border-left:3px solid #f0b030;"
		"padding:.5em .8em}.box{background:#1a1d22;padding:.7em .8em;margin:.6em 0}.foot{color:#7c848e}"
		"form.i{display:inline;margin:0}input,button{background:#131518;color:#d4d9e0;border:1px solid #2c3138;"
		"padding:.25em .6em;font:inherit}button{cursor:pointer}button:hover{background:#1fb8e8;color:#050a10}"
		"</style><title>";

	char Pin[16], PinUrl[48];
	Param (m_Query, "pin", Pin, sizeof Pin);
	for (char *p = Pin; *p != '\0'; p++) if (*p < '0' || *p > '9') *p = '\0';	// digits only, in the links
	strcpy (PinUrl, "&amp;pin=");
	strcat (PinUrl, Pin);
	unsigned nWait;
	const char *pRefused = PinRefused (Pin, &nWait);
	char Message[200] = "";
	char Decoded[FILES_PATH], Dir[FILES_PATH];
	Param (m_Query, "dir", Decoded, sizeof Decoded);
	if (!SafePath (Decoded, Dir, sizeof Dir))
	{
		return Answer (400, "text/plain", "", 0);
	}
	if (pRefused == 0 && strcmp (m_Method, "POST") == 0)
	{
		if (m_bMultipart)
		{
			CString Text;
			Multipart (Dir, &Text);
			strncpy (Message, Text, sizeof Message - 1);
		}
		else if (m_bForm)
		{
			char Form[2048], Op[16], Name[FILES_PATH];
			ReadForm (Form, sizeof Form);
			Param (Form, "op", Op, sizeof Op);
			Param (Form, "name", Name, sizeof Name);
			if (strcmp (Op, "mkdir") == 0 || strcmp (Op, "rm") == 0)
			{
				CString Text;
				unsigned nFiles, nFolders;
				u64 nBytes;
				Operation (Op, Dir, Name, "", &Text, &nFiles, &nFolders, &nBytes);
				strncpy (Message, Text, sizeof Message - 1);
			}
		}
	}
	else if (pRefused != 0 && m_nBodyLeft > CHUNK)
	{
		m_bClose = TRUE;
	}
	Append (O, Head);
	AppendHtml (O, s_App.pTitle);
	Append (O, "</title></head><body><h1>");
	AppendHtml (O, s_App.pName);
	Append (O, "</h1>");
	if (pRefused != 0)
	{
		Append (O, strcmp (pRefused, "wrong") == 0 ? "<p class=\"msg\">That PIN is not the one on the TV.</p>"
			   : strcmp (pRefused, "pause") == 0 ? "<p class=\"msg\">Too many wrong PINs: wait half a minute.</p>" : "");
		Append (O, "<form class=\"box\" method=\"get\" action=\"/plain\">The PIN shown on the TV: "
			   "<input name=\"pin\" size=\"6\" inputmode=\"numeric\" autofocus> <button>Open</button></form></body></html>");
		return AnswerOut (O, "text/html; charset=utf-8");
	}

	Append (O, "<p class=\"path\"><a href=\"/plain?dir=");
	Append (O, PinUrl);
	Append (O, "\">SD:</a>");
	for (const char *p = Dir; *p != '\0'; )
	{
		const char *pEnd = strchr (p, '/');
		const unsigned n = pEnd != 0 ? (unsigned) (pEnd - Dir) : strlen (Dir);
		char Part[FILES_PATH], Name[FILES_PATH];
		strncpy (Part, Dir, n);
		Part[n] = '\0';
		const unsigned nStart = (unsigned) (p - Dir);
		strncpy (Name, p, n - nStart);
		Name[n - nStart] = '\0';
		Append (O, " / <a href=\"/plain?dir=");
		AppendUrl (O, Part);
		Append (O, PinUrl);
		Append (O, "\">");
		AppendHtml (O, Name);
		Append (O, "</a>");
		p = pEnd != 0 ? pEnd + 1 : Dir + n;
	}
	Append (O, "</p>");
	if (Message[0] != '\0')
	{
		Append (O, "<p class=\"msg\">");
		AppendHtml (O, Message);
		Append (O, "</p>");
	}

	CString FolderPath;
	FolderPath.Format ("SD:/%s", Dir);
	FATFS_DIR Directory;
	FILINFO Info;
	const boolean bFolder = f_opendir (&Directory, FolderPath) == FR_OK;
	if (!bFolder)
	{
		Append (O, "<p class=\"msg\">No such folder.</p>");
	}
	Append (O, "<table>");
	unsigned nItems = 0;
	while (bFolder && O.n + 2048 < O.nMax && f_readdir (&Directory, &Info) == FR_OK && Info.fname[0] != '\0')
	{
		CString Relative;
		Join (Dir, Info.fname, &Relative);
		if ((Info.fattrib & (AM_HID | AM_SYS)) || CRMFiles::Protection (Relative) == 3)
		{
			continue;
		}
		nItems++;
		const boolean bDir = (Info.fattrib & AM_DIR) != 0;
		Append (O, "<tr><td>");
		if (bDir)
		{
			Append (O, "<a href=\"/plain?dir=");
			AppendUrl (O, Relative);
			Append (O, PinUrl);
			Append (O, "\"><b>");
			AppendHtml (O, Info.fname);
			Append (O, "/</b></a></td><td class=\"s\">folder");
		}
		else
		{
			Append (O, "<a href=\"/get/");
			AppendUrl (O, Relative);
			Append (O, "?pin=");
			Append (O, Pin);
			Append (O, "\" download>");
			AppendHtml (O, Info.fname);
			Append (O, "</a></td><td class=\"s\">");
			CString Size;
			FormatSize (Info.fsize, &Size);
			Append (O, Size);
		}
		Append (O, "</td><td class=\"a\">");
		if (!Untouchable (Relative))
		{
			Append (O, "<form class=\"i\" method=\"post\" action=\"/plain?dir=");
			AppendUrl (O, Dir);
			Append (O, PinUrl);
			Append (O, "\" onsubmit=\"return confirm('Delete ");
			AppendHtml (O, Info.fname);
			Append (O, bDir ? " and everything in it?')\">" : "?')\">");
			Append (O, "<input type=\"hidden\" name=\"op\" value=\"rm\"><input type=\"hidden\" name=\"name\" value=\"");
			AppendHtml (O, Info.fname);
			Append (O, "\"><button>delete</button></form>");
		}
		Append (O, "</td></tr>");
	}
	if (bFolder)
	{
		f_closedir (&Directory);
	}
	if (nItems == 0 && bFolder)
	{
		Append (O, "<tr><td colspan=\"3\">(empty)</td></tr>");
	}
	Append (O, "</table>");

	Append (O, "<div class=\"box\"><form method=\"post\" enctype=\"multipart/form-data\" action=\"/plain?dir=");
	AppendUrl (O, Dir);
	Append (O, PinUrl);
	Append (O, "\">Upload here: <input type=\"file\" name=\"file\" multiple> <button>Upload</button></form></div>");
	Append (O, "<div class=\"box\"><form method=\"post\" action=\"/plain?dir=");
	AppendUrl (O, Dir);
	Append (O, PinUrl);
	Append (O, "\"><input type=\"hidden\" name=\"op\" value=\"mkdir\">New folder: <input name=\"name\" size=\"24\"> "
		   "<button>Make it</button></form></div>");
	DWORD nFree = 0;
	FATFS *pFS = 0;
	if (f_getfree ("SD:", &nFree, &pFS) == FR_OK && pFS != 0)
	{
		CString Free, Total, Line;
		FormatSize ((u64) nFree * pFS->csize * 512, &Free);
		FormatSize ((u64) (pFS->n_fatent - 2) * pFS->csize * 512, &Total);
		Line.Format ("<p class=\"foot\">%s free of %s. <a href=\"/\">The full page</a>.</p>", (const char *) Free,
			     (const char *) Total);
		Append (O, Line);
	}
	Append (O, "</body></html>");
	return AnswerOut (O, "text/html; charset=utf-8");
}

/* ---------------------------------------------------------------- the listener */

CFilesServer::CFilesServer (CNetSubSystem *pNet)
:	m_pNet (pNet)
{
}

void CFilesServer::Run (void)
{
	CSocket Listener (m_pNet, IPPROTO_TCP);
	if (Listener.Bind (FILES_PORT) < 0 || Listener.Listen (CONNECTIONS_MAX) < 0)
	{
		CLogger::Get ()->Write (From, LogError, "port %u can't be listened on", FILES_PORT);
		return;
	}
	for (;;)
	{
		while (CFilesConnection::s_nCount >= CONNECTIONS_MAX)	// the browsers' connections close when idle
		{
			CScheduler::Get ()->MsSleep (20);
		}
		CIPAddress ForeignIP;
		u16 nForeignPort;
		CSocket *pConnection = Listener.Accept (&ForeignIP, &nForeignPort);
		if (pConnection == 0)
		{
			CScheduler::Get ()->MsSleep (100);
			continue;
		}
		new CFilesConnection (pConnection);			// a task of its own, gone with its connection
	}
}
