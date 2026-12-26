// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmfat32: a FAT32 volume made on a disk by sector writes (MetalNext's card image maker), as
// FatFs's f_mkfs makes one, which Circle's build leaves out: an MBR with one partition from sector 63 (type 0x0C), the
// boot sector and its backup (6), FSInfo (1, 7), two FATs, the root folder in cluster 2. 8 KB clusters (16 sectors), 4 KB
// below about 1 GB (a 512 MB disk would have a FAT16's count of 8 KB ones):
// a 1 GB disk gets about 131,000, well over FAT32's 65,525 that the Next's firmware insists on. Portable: no
// Circle, so the PC's tests make the same volume.
#ifndef RM_RMFAT32_H
#define RM_RMFAT32_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// write: count sectors of 512 bytes from sector; false on failure
typedef bool (*rm_fat32_write_t) (void *ctx, uint64_t sector, const void *buf, unsigned count);

// A FAT32 volume on a disk of sectors (at least 64 MB); false with why
bool rm_fat32_make (uint64_t sectors, rm_fat32_write_t write, void *ctx, char *why, size_t why_len);

#ifdef __cplusplus
}
#endif

#endif
