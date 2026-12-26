// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmimage: see rmimage.h.
#include "rmimage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rmfatfs.h"
#include <fatfs/diskio.h>

#define SECTOR		512u
#define CARD_DRIVE	0		// the card: FatFs's drive 0, "SD:"

CRMImage::CRMImage (void)
:	m_nSectors (0),
	m_nClusterSectors (0),
	m_pRuns (0),
	m_nRuns (0),
	m_pFs (0),
	m_pCombine (0),
	m_nCombineMax (0),
	m_nCombineFirst (0),
	m_nCombined (0)
{
	m_Volume[0] = '\0';
}

CRMImage::~CRMImage (void)
{
	Unmount ();
	CombineWrites (0);
}

bool CRMImage::Mount (const char *pPath, const char *pVolume, char *pWhy, size_t nWhyLen)
{
	Unmount ();
	if (!Open (pPath, pWhy, nWhyLen))
	{
		return false;
	}
	FATFS *pFs = (FATFS *) calloc (1, sizeof (FATFS));
	const FRESULT Result = pFs != 0 ? f_mount (pFs, pVolume, 1) : FR_NOT_ENOUGH_CORE;
	if (Result != FR_OK)
	{
		if (pFs != 0) f_mount (0, pVolume, 0);
		free (pFs);
		Close ();
		snprintf (pWhy, nWhyLen, Result == FR_NO_FILESYSTEM ? "no FAT volume in it" : "it did not mount (FatFs %d)",
			  (int) Result);
		return false;
	}
	m_pFs = pFs;
	snprintf (m_Volume, sizeof m_Volume, "%s", pVolume);
	return true;
}

void CRMImage::Unmount (void)
{
	if (m_pFs != 0)
	{
		f_mount (0, m_Volume, 0);
		free (m_pFs);
		m_pFs = 0;
	}
	Close ();
}

bool CRMImage::Open (const char *pPath, char *pWhy, size_t nWhyLen)
{
	Close ();
	FIL *pFile = (FIL *) calloc (1, sizeof (FIL));
	if (pFile == 0)
	{
		snprintf (pWhy, nWhyLen, "out of memory");
		return false;
	}
	FRESULT Result = f_open (pFile, pPath, FA_READ);
	if (Result != FR_OK)
	{
		free (pFile);
		snprintf (pWhy, nWhyLen, "cannot open it (FatFs %d)", (int) Result);
		return false;
	}
	FATFS *pFs = pFile->obj.fs;
	const uint64_t nSize = f_size (pFile);
	const uint64_t nClusterBytes = (uint64_t) pFs->csize * SECTOR;
	const uint32_t nClusters = (uint32_t) ((nSize + nClusterBytes - 1) / nClusterBytes);
	if (nSize < 64 * SECTOR || pFs->fs_type == 0)
	{
		f_close (pFile);
		free (pFile);
		snprintf (pWhy, nWhyLen, "too small for a disk");
		return false;
	}

	// The chain, a cluster at a time: a seek to each cluster's end follows one FAT entry. f_lseek goes forward from
	// the current cluster; an offset on a cluster's boundary stays in the cluster before it, and one on a sector's
	// boundary reads no data
	unsigned nMax = 16, nRuns = 0;
	TRun *pRuns = (TRun *) malloc (nMax * sizeof (TRun));
	for (uint32_t i = 0; pRuns != 0 && i < nClusters; i++)
	{
		const uint64_t nEnd = (i + 1) * nClusterBytes;
		Result = f_lseek (pFile, (FSIZE_t) (nEnd < nSize ? nEnd : nSize));
		const DWORD nCluster = pFile->clust;
		if (Result != FR_OK || nCluster < 2 || nCluster >= pFs->n_fatent)
		{
			free (pRuns);
			pRuns = 0;
			break;
		}
		const uint64_t nSector = pFs->database + (uint64_t) (nCluster - 2) * pFs->csize;
		if (nRuns != 0)
		{
			TRun *pLast = &pRuns[nRuns - 1];
			if (pLast->nSector + (uint64_t) pLast->nCount * pFs->csize == nSector)
			{
				pLast->nCount++;
				continue;
			}
		}
		if (nRuns == nMax)
		{
			nMax *= 2;
			TRun *pMore = (TRun *) realloc (pRuns, nMax * sizeof (TRun));
			if (pMore == 0)
			{
				free (pRuns);
				pRuns = 0;
				break;
			}
			pRuns = pMore;
		}
		pRuns[nRuns++] = (TRun) {i, 1, nSector};
	}
	m_nClusterSectors = pFs->csize;
	f_close (pFile);
	free (pFile);
	if (pRuns == 0)
	{
		snprintf (pWhy, nWhyLen, "its clusters could not be followed");
		return false;
	}
	m_pRuns = pRuns;
	m_nRuns = nRuns;
	m_nSectors = nSize / SECTOR;
	return true;
}

void CRMImage::Close (void)
{
	Flush ();
	free (m_pRuns);
	m_pRuns = 0;
	m_nRuns = 0;
	m_nSectors = 0;
}

bool CRMImage::Read (uint64_t nSector, void *pBuffer, unsigned nCount)
{
	if (m_nCombined != 0 && nSector < m_nCombineFirst + m_nCombined && nSector + nCount > m_nCombineFirst && !Flush ())
	{
		return false;			// the gathered writes first, where the read touches them
	}
	return Transfer (nSector, (uint8_t *) pBuffer, nCount, false);
}

bool CRMImage::Write (uint64_t nSector, const void *pBuffer, unsigned nCount)
{
	if (m_pCombine != 0)
	{
		return Combine (nSector, (const uint8_t *) pBuffer, nCount);
	}
	return Transfer (nSector, (uint8_t *) pBuffer, nCount, true);
}

void CRMImage::CombineWrites (unsigned nSectors)
{
	Flush ();
	free (m_pCombine);
	m_pCombine = nSectors != 0 ? (uint8_t *) malloc ((size_t) nSectors * 512) : 0;
	m_nCombineMax = m_pCombine != 0 ? nSectors : 0;
}

bool CRMImage::Flush (void)
{
	if (m_nCombined == 0)
	{
		return true;
	}
	const unsigned n = m_nCombined;
	m_nCombined = 0;
	return Transfer (m_nCombineFirst, m_pCombine, n, true);
}

bool CRMImage::Combine (uint64_t nSector, const uint8_t *pBuffer, unsigned nCount)
{
	if (m_nCombined != 0 && nSector >= m_nCombineFirst && nSector + nCount <= m_nCombineFirst + m_nCombined)
	{
		memcpy (m_pCombine + (nSector - m_nCombineFirst) * 512, pBuffer, (size_t) nCount * 512);	// again, inside
		return true;
	}
	const bool bNext = m_nCombined != 0 && nSector == m_nCombineFirst + m_nCombined;
	if (!bNext || m_nCombined + nCount > m_nCombineMax)
	{
		if (!Flush ())
		{
			return false;
		}
	}
	if (nCount > m_nCombineMax)
	{
		return Transfer (nSector, (uint8_t *) pBuffer, nCount, true);
	}
	if (m_nCombined == 0)
	{
		m_nCombineFirst = nSector;
	}
	memcpy (m_pCombine + (size_t) m_nCombined * 512, pBuffer, (size_t) nCount * 512);
	m_nCombined += nCount;
	return m_nCombined < m_nCombineMax || Flush ();
}

// The sectors, each piece within one run as one transfer on the card
bool CRMImage::Transfer (uint64_t nSector, uint8_t *pBuffer, unsigned nCount, bool bWrite)
{
	if (nCount == 0 || nSector >= m_nSectors || nCount > m_nSectors - nSector)
	{
		return false;
	}
	while (nCount != 0)
	{
		const uint32_t nCluster = (uint32_t) (nSector / m_nClusterSectors);
		unsigned nLow = 0, nHigh = m_nRuns;		// the run holding nCluster
		while (nHigh - nLow > 1)
		{
			const unsigned nMid = (nLow + nHigh) / 2;
			if (m_pRuns[nMid].nFirst <= nCluster) nLow = nMid; else nHigh = nMid;
		}
		const TRun *pRun = &m_pRuns[nLow];
		const uint64_t nInRun = nSector - (uint64_t) pRun->nFirst * m_nClusterSectors;
		const uint64_t nLeft = (uint64_t) pRun->nCount * m_nClusterSectors - nInRun;
		unsigned nPiece = nCount < nLeft ? nCount : (unsigned) nLeft;
		if (nPiece > RMIMAGE_MAX_TRANSFER)	// Circle's SD host (the 3B+'s) takes 512 KB a request at most:
		{					// more failed and left it failing every read
			nPiece = RMIMAGE_MAX_TRANSFER;
		}
		const LBA_t nCard = (LBA_t) (pRun->nSector + nInRun);
		const DRESULT Result = bWrite ? disk_write (CARD_DRIVE, pBuffer, nCard, nPiece)
					      : disk_read (CARD_DRIVE, pBuffer, nCard, nPiece);
		if (Result != RES_OK)
		{
			return false;
		}
		nSector += nPiece;
		pBuffer += (size_t) nPiece * SECTOR;
		nCount -= nPiece;
	}
	return true;
}

// For C: a CRMImage behind an opaque pointer
struct rm_image
{
	CRMImage	Image;
};

rm_image_t *rm_image_open (const char *path, char *why, size_t why_len)
{
	rm_image_t *p = new rm_image_t;
	if (!p->Image.Open (path, why, why_len))
	{
		delete p;
		return 0;
	}
	return p;
}

uint64_t rm_image_sectors (const rm_image_t *image)	{ return image->Image.GetSectors (); }
unsigned rm_image_runs (const rm_image_t *image)	{ return image->Image.GetRuns (); }

bool rm_image_read (rm_image_t *image, uint64_t sector, void *buf, unsigned count)
{
	return image->Image.Read (sector, buf, count);
}

bool rm_image_write (rm_image_t *image, uint64_t sector, const void *buf, unsigned count)
{
	return image->Image.Write (sector, buf, count);
}

void rm_image_close (rm_image_t *image)
{
	delete image;
}

extern "C" bool rm_file_stamp (const char *path, uint64_t *size, uint32_t *stamp)
{
	FILINFO Info;
	if (f_stat (path, &Info) != FR_OK || (Info.fattrib & AM_DIR))
	{
		return false;
	}
	*size = Info.fsize;
	*stamp = (uint32_t) Info.fdate << 16 | Info.ftime;
	return true;
}
