// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmunzip: extracts a zip archive on the card into a folder of the card (a catalog's release is a zip per Pi
// model). Stored and deflated entries (tinfl.h, public domain), streamed through a 32 KB
// window, each entry's size and CRC-32 checked; no zip64, no encryption. Only the entries under a prefix are taken,
// the prefix stripped; a name with "..", "\", ":" or an empty part is refused, so nothing lands outside the folder.
// Files through FatFs directly (components/rmfiles mounts the card).
//
// An app builds with COMPONENTS += rmunzip, OBJS += rmunzip.o.
#ifndef RM_RMUNZIP_H
#define RM_RMUNZIP_H

#include <circle/string.h>
#include <circle/types.h>

// Progress, if given (MetalNext's NextZXOS download): the files written whole so far and the bytes, called
// after each file and every 512 KB within one; FALSE stops it ("unzip_failed=cancelled"; the files written stay)
typedef boolean TRMUnzipProgress (unsigned nFiles, u64 nBytes, void *pParam);

// pZip and pDest relative to the card's root ("APPS/x.zip", "APPS/x.new"); pPrefix the entries' common folder
// ("APPS/x/", or "" for all). TRUE if every entry under the prefix was written whole; the report says how many, how
// much, how long, or what failed.
boolean RMUnzip (const char *pZip, const char *pPrefix, const char *pDest, CString *pReport,
		 TRMUnzipProgress *pProgress = 0, void *pParam = 0);

#endif
