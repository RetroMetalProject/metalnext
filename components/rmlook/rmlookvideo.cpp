// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmlook on the Pi: see rmlookvideo.h.
#include "rmlookvideo.h"

#include <circle/string.h>
#include "rmvideo.h"

boolean RMLookVideoKeep (const TRMSurface &F, boolean bTV, const char *pId)
{
	CString Mode, Old;
	unsigned nSeconds = 0, nTotal = 10;
	if (!CRMVideo::GetTrial (&Mode, &Old, &nSeconds, &nTotal))
	{
		return FALSE;
	}
	const TRMLookApp *pApp = RMLookApp (pId);
	RMLookKeepOver (F, RMLookVideoRows (F, bTV), RMLookVideoOverscan (), pApp != 0 ? pApp->pName : "",
			pApp != 0 ? &pApp->Deco : 0, Mode, Old, (int) nSeconds, (int) nTotal);
	return TRUE;
}

int RMLookVideoRows (const TRMSurface &F, boolean bTV)
{
	return bTV ? (CRMVideo::IsTVFullLines () ? 1 : 2) : F.nWidth < 1280 ? 1 : 0;
}

boolean RMLookVideoOverscan (void)
{
	return CRMVideo::GetOutput () == RMVideoComposite;
}
