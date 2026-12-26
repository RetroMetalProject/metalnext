// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmapps: switching apps by a boot file and a reboot. See rmapps.h.
#include "rmapps.h"

#include <circle/koptions.h>
#include <circle/logger.h>
#include <circle/util.h>
#include "rmclock.h"
#include "rmfatfs.h"

static const char From[] = "rmapps";
static const char AppTxt[] = "SD:/app.txt";
static const char AppTmp[] = "SD:/app.tmp";

boolean CRMApps::ValidName (const char *pName)
{
	const unsigned nLength = strlen (pName);
	if (nLength == 0 || nLength > RMAPPS_NAME_MAX)
	{
		return FALSE;
	}
	for (const char *p = pName; *p != '\0'; p++)
	{
		const char ch = *p;
		if (!(   (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')
		      || ch == '-' || ch == '_'))
		{
			return FALSE;
		}
	}

	return TRUE;
}

CRMApps::CRMApps (CRMFiles *pFiles)
:	m_pFiles (pFiles),
	m_pLink (0)
{
}

void CRMApps::Register (CRMLink *pLink)
{
	m_pLink = pLink;
	pLink->Register ("apps", CmdApps, this, "the app folders with a kernel for this model");
	pLink->Register ("slot", CmdSlot, this, "this kernel's folder, and what app.txt boots next");
	pLink->Register ("launch", CmdLaunch, this, "launch <name>: write app.txt for APPS/<name>/ and reboot");
	pLink->Register ("exit", CmdExit, this, "empty app.txt and reboot into the root (the launcher)");
}

boolean CRMApps::s_bStandalone = FALSE;

const char *CRMApps::Slot (void)
{
	return CKernelOptions::Get ()->GetAppOptionString ("rmapp", "root");
}

boolean CRMApps::SetNext (const char *pName, CString *pError)
{
	if (!m_pFiles->IsMounted ())
	{
		*pError = "no_card";
		return FALSE;
	}

	CString Content;
	if (pName != 0)
	{
		if (!ValidName (pName))
		{
			*pError = "bad_name";
			return FALSE;
		}

		CString Kernel;
		Kernel.Format ("SD:/" RMAPPS_FOLDER "/%s/" RMAPPS_KERNEL, pName);
		FILINFO Info;
		if (f_stat (Kernel, &Info) != FR_OK || Info.fsize == 0)
		{
			pError->Format ("no_kernel " RMAPPS_FOLDER "/%s/" RMAPPS_KERNEL, pName);
			return FALSE;
		}

		Content.Format ("# Written by the launcher (components/rmapps): the app to boot\n"
				"os_prefix=" RMAPPS_FOLDER "/%s/\n", pName);

		// the app's own video modes (components/rmvideo): its HDMI and composite lines, after
		// video.txt's in config.txt, so they win for this app's boots only; and the GPU's
		// scaling filter for a frame smaller than the display (the card's scaling_kernel=8 otherwise)
		CString Own;
		Own.Format ("SD:/" RMAPPS_FOLDER "/%s/video.txt", pName);
		FIL File;
		if (f_open (&File, Own, FA_READ | FA_OPEN_EXISTING) == FR_OK)
		{
			char Line[64];
			while (f_gets (Line, sizeof Line, &File) != 0)
			{
				if (   strncmp (Line, "hdmi_group=", 11) == 0 || strncmp (Line, "hdmi_mode=", 10) == 0
				    || strncmp (Line, "sdtv_mode=", 10) == 0 || strncmp (Line, "sdtv_aspect=", 12) == 0
				    || strncmp (Line, "disable_overscan=", 17) == 0
				    || strncmp (Line, "scaling_kernel=", 15) == 0)	// the GPU's filter
				{
					Content.Append (Line);
					if (Line[strlen (Line) - 1] != '\n')
					{
						Content.Append ("\n");
					}
				}
			}
			f_close (&File);
		}
	}
	else
	{
		// the app being left, for the launcher's star; the firmware ignores comments
		Content = "# Written by the launcher (components/rmapps): empty, so the root boots\n";
		if (strcmp (Slot (), "root") != 0)
		{
			CString Last;
			Last.Format ("# last=%s\n", Slot ());
			Content.Append (Last);
		}
	}

	// the time for the next kernel, which may have no network: used once there
	CRMClock::LeaveTime ();

	// app.tmp, then app.txt replaced by it. A power cut between the two leaves no app.txt, and the
	// firmware then boots the root (not confirmed), which is the safe side.
	FIL File;
	FRESULT Result = f_open (&File, AppTmp, FA_WRITE | FA_CREATE_ALWAYS);
	if (Result != FR_OK)
	{
		pError->Format ("open fresult=%d", (int) Result);
		return FALSE;
	}
	UINT nWritten;
	Result = f_write (&File, (const char *) Content, Content.GetLength (), &nWritten);
	FRESULT CloseResult = f_close (&File);
	if (Result != FR_OK || CloseResult != FR_OK || nWritten != Content.GetLength ())
	{
		f_unlink (AppTmp);
		pError->Format ("write fresult=%d", (int) (Result != FR_OK ? Result : CloseResult));
		return FALSE;
	}

	f_unlink (AppTxt);
	Result = f_rename (AppTmp, AppTxt);
	if (Result != FR_OK)
	{
		pError->Format ("rename fresult=%d", (int) Result);
		return FALSE;
	}

	CLogger::Get ()->Write (From, LogNotice, "next boot: %s", pName != 0 ? pName : "root");

	return TRUE;
}

boolean CRMApps::CmdApps (int argc, char **argv, CString *pReply, void *pParam)
{
	FATFS_DIR Directory;
	if (f_opendir (&Directory, "SD:/" RMAPPS_FOLDER) != FR_OK)
	{
		*pReply = "n=0";
		return TRUE;
	}

	CString Names;
	unsigned nCount = 0;
	FILINFO Info;
	while (f_readdir (&Directory, &Info) == FR_OK && Info.fname[0] != '\0')
	{
		if (!(Info.fattrib & AM_DIR) || !ValidName (Info.fname))
		{
			continue;
		}
		CString Kernel;
		Kernel.Format ("SD:/" RMAPPS_FOLDER "/%s/" RMAPPS_KERNEL, Info.fname);
		FILINFO KernelInfo;
		if (f_stat (Kernel, &KernelInfo) == FR_OK && KernelInfo.fsize > 0 && Names.GetLength () < 700)
		{
			Names.Append (" ");
			Names.Append (Info.fname);
			nCount++;
		}
	}
	f_closedir (&Directory);

	pReply->Format ("n=%u", nCount);
	pReply->Append (Names);

	return TRUE;
}

boolean CRMApps::CmdSlot (int argc, char **argv, CString *pReply, void *pParam)
{
	// what app.txt says now: the os_prefix line, if any
	CString Next ("root");
	FIL File;
	if (f_open (&File, AppTxt, FA_READ) == FR_OK)
	{
		char Buffer[256];
		UINT nRead = 0;
		f_read (&File, Buffer, sizeof Buffer - 1, &nRead);
		f_close (&File);
		Buffer[nRead] = '\0';
		const char *p = strstr (Buffer, "os_prefix=" RMAPPS_FOLDER "/");
		if (p != 0)
		{
			p += strlen ("os_prefix=" RMAPPS_FOLDER "/");
			char Name[RMAPPS_NAME_MAX + 1];
			unsigned n = 0;
			while (*p != '\0' && *p != '/' && *p != '\n' && n < RMAPPS_NAME_MAX)
			{
				Name[n++] = *p++;
			}
			Name[n] = '\0';
			Next = Name;
		}
	}
	else
	{
		Next = "root(no_app.txt)";
	}

	pReply->Format ("slot=%s next=%s kernel=" RMAPPS_KERNEL, Slot (), (const char *) Next);

	return TRUE;
}

boolean CRMApps::CmdLaunch (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMApps *pThis = (CRMApps *) pParam;
	if (argc < 2)
	{
		*pReply = "usage: launch <name>";
		return FALSE;
	}
	if (!pThis->SetNext (argv[1], pReply))
	{
		return FALSE;
	}

	pThis->m_pLink->RequestReboot ();
	pReply->Format ("next=%s rebooting", argv[1]);

	return TRUE;
}

boolean CRMApps::CmdExit (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMApps *pThis = (CRMApps *) pParam;
	if (s_bStandalone)
	{
		*pReply = "standalone: no launcher (reboot restarts this app)";
		return FALSE;
	}
	if (!pThis->SetNext (0, pReply))
	{
		return FALSE;
	}

	pThis->m_pLink->RequestReboot ();
	*pReply = "next=root rebooting";

	return TRUE;
}
