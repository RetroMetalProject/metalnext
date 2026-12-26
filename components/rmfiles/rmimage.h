// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmimage: a disk image file on the card (an SD card's, as the Next's) as a disk of its own,
// for FatFs to mount as a second volume. Opening maps the file's clusters onto the card's sectors once: FatFs walks
// the file's cluster chain forward, a cluster at a time, and the runs of consecutive clusters are kept. From then on
// a sector of the image is read or written on the card directly (FatFs's disk_read and disk_write on the card's
// drive 0), never through a seek in the file: Circle's FatFs has no fast seek, so each seek backwards walks the
// chain from the file's start (a 1 GB image: up to 256 FAT sectors a seek).
//
// While an image is open its file must not be deleted, moved, truncated or written through FatFs (its clusters
// could go to another file): the caller keeps to that. Writes change the image's sectors, not the file's size or
// date. Portable: FatFs and its disk interface only, so the PC's drafts use it too.
#ifndef RM_RMIMAGE_H
#define RM_RMIMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The sectors a transfer on the card takes at most: Circle's SD host driver (sdhost.cpp, the 3B+'s) refuses requests
// over 512 KB (max_req_size), and a larger one left the controller failing every read after it
#define RMIMAGE_MAX_TRANSFER	1024

#ifdef __cplusplus
extern "C" {
#endif

// For C (MetalNext's SD card): an image opened by its FatFs path, NULL if it can't be (why says why);
// sectors of 512 bytes
typedef struct rm_image rm_image_t;
rm_image_t *rm_image_open (const char *path, char *why, size_t why_len);
uint64_t rm_image_sectors (const rm_image_t *image);
unsigned rm_image_runs (const rm_image_t *image);
bool rm_image_read (rm_image_t *image, uint64_t sector, void *buf, unsigned count);
bool rm_image_write (rm_image_t *image, uint64_t sector, const void *buf, unsigned count);
void rm_image_close (rm_image_t *image);
// A file's size and FatFs date and time (fdate << 16 | ftime) by its FatFs path, which circle-stdlib's stat leaves
// out (what MetalNext's base was made from); false if there is no such file
bool rm_file_stamp (const char *path, uint64_t *size, uint32_t *stamp);

#ifdef __cplusplus
}

class CRMImage
{
public:
	CRMImage (void);
	~CRMImage (void);

	// pPath: the image's FatFs path ("SD:/METALNEXT/nextzxos.img"). False if it can't be read or mapped (pWhy says why)
	bool Open (const char *pPath, char *pWhy, size_t nWhyLen);
	void Close (void);
	bool IsOpen (void) const		{ return m_nSectors != 0; }

	uint64_t GetSectors (void) const	{ return m_nSectors; }	// 512 bytes each
	unsigned GetRuns (void) const		{ return m_nRuns; }	// 1: the file is in one piece

	// Open, then FatFs's mount of the volume whose disk this image is (pVolume "SD2:": on the Pi the platform has
	// registered the device that volume reads, rmimagedevice.h); false if either fails (no FAT volume in it...)
	bool Mount (const char *pPath, const char *pVolume, char *pWhy, size_t nWhyLen);
	void Unmount (void);			// and Close

	bool Read (uint64_t nSector, void *pBuffer, unsigned nCount);
	bool Write (uint64_t nSector, const void *pBuffer, unsigned nCount);

	// Writes combined (MetalNext's card image maker): consecutive writes gathered in a buffer of nSectors and
	// written as one when it fills, when a write isn't the next sectors, before a read touching them, and by Flush,
	// Close and Unmount (FatFs writes a file a cluster at a time: 8 KB). Off by default (0: off, and flushed)
	void CombineWrites (unsigned nSectors);	// up to RMIMAGE_MAX_TRANSFER sectors are written as one
	bool Flush (void);

private:
	struct TRun
	{
		uint32_t	nFirst;		// the file's cluster index where the run starts
		uint32_t	nCount;		// clusters in it
		uint64_t	nSector;	// the card's sector where it starts
	};

	bool Transfer (uint64_t nSector, uint8_t *pBuffer, unsigned nCount, bool bWrite);
	bool Combine (uint64_t nSector, const uint8_t *pBuffer, unsigned nCount);

private:
	uint64_t	m_nSectors;
	unsigned	m_nClusterSectors;
	TRun		*m_pRuns;
	unsigned	m_nRuns;
	void		*m_pFs;			// FatFs's FATFS while mounted
	char		m_Volume[8];
	uint8_t		*m_pCombine;		// CombineWrites's buffer, 0: off
	unsigned	m_nCombineMax;		// its size in sectors
	uint64_t	m_nCombineFirst;	// the sectors gathered in it
	unsigned	m_nCombined;
};

#endif

#endif
