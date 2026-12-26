// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// FatFs, with its DIR called FATFS_DIR: newlib (circle-stdlib) has a DIR of its own. As
// circle-stdlib's include/wrap_fatfs.h; our code includes FatFs only through this header.
#ifndef RM_RMFATFS_H
#define RM_RMFATFS_H

#define DIR FATFS_DIR
#include <fatfs/ff.h>
#undef DIR

#endif
