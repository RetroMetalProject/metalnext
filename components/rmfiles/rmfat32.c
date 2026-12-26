// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmfat32 (rmfat32.h): a FAT32 volume made by sector writes, laid out as FatFs's f_mkfs lays it out for an MBR disk
// (FatFs's ff.c, R0.16: the partition from sector 63, 32 reserved sectors, two FATs, the root folder at cluster 2).
#include "rmfat32.h"

#include <stdio.h>
#include <string.h>

#define SECTOR		512
#define PART_START	63			// FatFs's for an MBR disk (N_SEC_TRACK)
#define RESERVED	32
#define SPC		16			// sectors a cluster: 8 KB; 4 KB (8) where 8 KB would make too few for FAT32
#define BATCH		64			// zeroed sectors a write

static void Put16 (uint8_t *p, unsigned v)	{ p[0] = (uint8_t) v; p[1] = (uint8_t) (v >> 8); }
static void Put32 (uint8_t *p, uint32_t v)	{ Put16 (p, v & 0xFFFF); Put16 (p + 2, v >> 16); }

bool rm_fat32_make (uint64_t sectors, rm_fat32_write_t write, void *ctx, char *why, size_t why_len)
{
	if (sectors < 64ull * 2048 || sectors > 0xFFFFFFFFull)
	{
		snprintf (why, why_len, "a disk of %llu sectors: not 64 MB to 2 TB", (unsigned long long) sectors);
		return false;
	}
	const uint32_t part = (uint32_t) (sectors - PART_START);
	// the FAT's size: an entry a cluster and two more, the clusters what is left after the FATs. 8 KB clusters from about
	// 1 GB; a 512 MB disk would get 65,466 of them, a FAT16's count, so 4 KB there
	unsigned spc = SPC;
	uint32_t fatsz = 0, clusters = 0;
	for (;;)
	{
		fatsz = (uint32_t) ((((uint64_t) (part - RESERVED) / spc + 2) * 4 + SECTOR - 1) / SECTOR);
		clusters = (part - RESERVED - 2 * fatsz) / spc;
		if (clusters >= 65526 || spc == 1) break;
		spc /= 2;
	}
	if (clusters < 65526)
	{
		snprintf (why, why_len, "%u clusters: too few for FAT32", (unsigned) clusters);
		return false;
	}
	static uint8_t buf[SECTOR * BATCH];

	// the MBR: one partition, FAT32 with LBA (0x0C), CHS fields at their limits as FatFs writes them for large disks
	memset (buf, 0, SECTOR);
	uint8_t *e = buf + 446;
	e[0] = 0x00;
	e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;	// the start's CHS: past 1024 cylinders
	e[4] = 0x0C;
	e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
	Put32 (e + 8, PART_START);
	Put32 (e + 12, part);
	buf[510] = 0x55; buf[511] = 0xAA;
	if (!write (ctx, 0, buf, 1)) goto fail;

	// the reserved area, the FATs and the root folder's cluster zeroed first
	memset (buf, 0, sizeof buf);
	const uint64_t to = (uint64_t) PART_START + RESERVED + 2 * fatsz + spc;
	for (uint64_t s = PART_START; s < to; s += BATCH)
	{
		if (!write (ctx, s, buf, (unsigned) (to - s < BATCH ? to - s : BATCH))) goto fail;
	}

	// the boot sector (and its backup at 6)
	buf[0] = 0xEB; buf[1] = 0xFE; buf[2] = 0x90;		// a jump, as FatFs's
	memcpy (buf + 3, "MSWIN4.1", 8);
	Put16 (buf + 11, SECTOR);
	buf[13] = (uint8_t) spc;
	Put16 (buf + 14, RESERVED);
	buf[16] = 2;						// FATs
	buf[21] = 0xF8;						// a fixed disk
	Put16 (buf + 24, 63);					// sectors a track
	Put16 (buf + 26, 255);					// heads
	Put32 (buf + 28, PART_START);				// hidden sectors
	Put32 (buf + 32, part);
	Put32 (buf + 36, fatsz);
	Put32 (buf + 44, 2);					// the root folder's cluster
	Put16 (buf + 48, 1);					// FSInfo
	Put16 (buf + 50, 6);					// the backup
	buf[64] = 0x80;						// the drive
	buf[66] = 0x29;
	Put32 (buf + 67, (uint32_t) (sectors * 2654435761u));	// a volume serial
	memcpy (buf + 71, "NO NAME    ", 11);
	memcpy (buf + 82, "FAT32   ", 8);
	buf[510] = 0x55; buf[511] = 0xAA;
	if (!write (ctx, PART_START, buf, 1) || !write (ctx, PART_START + 6, buf, 1)) goto fail;

	// FSInfo (and its backup at 7): every cluster free but the root's
	memset (buf, 0, SECTOR);
	Put32 (buf, 0x41615252);
	Put32 (buf + 484, 0x61417272);
	Put32 (buf + 488, clusters - 1);
	Put32 (buf + 492, 3);
	Put32 (buf + 508, 0xAA550000);
	if (!write (ctx, PART_START + 1, buf, 1) || !write (ctx, PART_START + 7, buf, 1)) goto fail;

	// the FATs' first entries: the media, the end mark, the root folder's one cluster
	memset (buf, 0, SECTOR);
	Put32 (buf, 0x0FFFFFF8);
	Put32 (buf + 4, 0x0FFFFFFF);
	Put32 (buf + 8, 0x0FFFFFFF);
	for (int f = 0; f < 2; f++)
	{
		if (!write (ctx, (uint64_t) PART_START + RESERVED + (uint64_t) f * fatsz, buf, 1)) goto fail;
	}
	return true;

fail:
	snprintf (why, why_len, "a write to the disk failed");
	return false;
}
