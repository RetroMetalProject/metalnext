// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmimagedevice: see rmimagedevice.h.
#include "rmimagedevice.h"

#include <circle/devicenameservice.h>

#define SECTOR	512

CRMImageDevice::CRMImageDevice (CRMImage *pImage, const char *pName)
:	m_pImage (pImage),
	m_pName (pName),
	m_ullOffset (0)
{
	CDeviceNameService::Get ()->AddDevice (m_pName, this, TRUE);
}

CRMImageDevice::~CRMImageDevice (void)
{
	CDeviceNameService::Get ()->RemoveDevice (m_pName, TRUE);
}

// FatFs's disk layer seeks to a sector, then reads or writes whole sectors
int CRMImageDevice::Read (void *pBuffer, size_t nCount)
{
	if (m_ullOffset % SECTOR != 0 || nCount % SECTOR != 0
	    || !m_pImage->Read (m_ullOffset / SECTOR, pBuffer, (unsigned) (nCount / SECTOR)))
	{
		return -1;
	}
	m_ullOffset += nCount;
	return (int) nCount;
}

int CRMImageDevice::Write (const void *pBuffer, size_t nCount)
{
	if (m_ullOffset % SECTOR != 0 || nCount % SECTOR != 0
	    || !m_pImage->Write (m_ullOffset / SECTOR, pBuffer, (unsigned) (nCount / SECTOR)))
	{
		return -1;
	}
	m_ullOffset += nCount;
	return (int) nCount;
}

u64 CRMImageDevice::Seek (u64 ullOffset)
{
	m_ullOffset = ullOffset;
	return ullOffset;
}

u64 CRMImageDevice::GetSize (void) const
{
	return m_pImage->IsOpen () ? m_pImage->GetSectors () * SECTOR : (u64) -1;
}

// The two volumes' images, shared by every user of them (File Commander's panels, MetalNext's card image maker): one
// device a name can be registered
CRMImage *RMImageSlot (unsigned nSlot)
{
	static CRMImage s_Image[2];
	static CRMImageDevice *s_pDevice[2];
	if (nSlot >= 2)
	{
		return 0;
	}
	if (s_pDevice[nSlot] == 0)
	{
		s_pDevice[nSlot] = new CRMImageDevice (&s_Image[nSlot], nSlot == 0 ? RMIMAGE_DEVICE : RMIMAGE_DEVICE2);
	}
	return &s_Image[nSlot];
}
