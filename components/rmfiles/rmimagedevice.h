// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmimagedevice: a CRMImage (rmimage.h) as the Circle device behind a FatFs volume. Circle's FatFs finds
// a volume's disk by a device name: "SD2:" by "emmc2", which only a Pi 5's second card has, and (a second image)
// "FD:" by "ufd1", a USB floppy drive's: on the 3B+ both names are free. Registered once; it answers while its image
// is open, and fails reads and writes otherwise.
#ifndef RM_RMIMAGEDEVICE_H
#define RM_RMIMAGEDEVICE_H

#include <circle/device.h>
#include <circle/types.h>

#include "rmimage.h"

#define RMIMAGE_VOLUME		"SD2:"
#define RMIMAGE_DEVICE		"emmc2"
#define RMIMAGE_VOLUME2		"FD:"
#define RMIMAGE_DEVICE2		"ufd1"

class CRMImageDevice : public CDevice
{
public:
	CRMImageDevice (CRMImage *pImage, const char *pName = RMIMAGE_DEVICE);	// registered as pName
	~CRMImageDevice (void);

	int Read (void *pBuffer, size_t nCount) override;
	int Write (const void *pBuffer, size_t nCount) override;
	u64 Seek (u64 ullOffset) override;
	u64 GetSize (void) const override;

private:
	CRMImage	*m_pImage;
	const char	*m_pName;
	u64		m_ullOffset;
};

// The image behind SD2: (slot 0) or FD: (slot 1), its device registered at the first call. Circle's device names are
// one each, so every user of a volume takes its image here (File Commander's panels, MetalNext's card image maker);
// one at a time: nothing else may use the slot while it is open. 0 for another slot
CRMImage *RMImageSlot (unsigned nSlot);

#endif
