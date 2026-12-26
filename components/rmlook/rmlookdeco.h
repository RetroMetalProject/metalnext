/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 David Crespo Tascón */
/*
 * rmlook's decorations as data, for C and C++ (each app's own, from its platform
 * or game, drawn in code): what every band's right end shows. A style and up to eight colours:
 *
 * - RMLOOK_DECO_SLANTED: parallel stripes slanting up to the right, each as wide as two fifths of the band's height:
 *   MetalNext's only (the Spectrum 128's four);
 * - RMLOOK_DECO_VERTICAL: upright stripes as wide, the band's full height: every other app's stripes;
 * - RMLOOK_DECO_CHIPS: squares half the band high in a row, a quarter of one apart (a palette).
 */
#ifndef RM_RMLOOKDECO_H
#define RM_RMLOOKDECO_H

#include <stdint.h>

enum { RMLOOK_DECO_NONE, RMLOOK_DECO_SLANTED, RMLOOK_DECO_VERTICAL, RMLOOK_DECO_CHIPS };

typedef struct
{
	int		style;		/* RMLOOK_DECO_* */
	int		count;		/* colours, 1 to 8 */
	uint32_t	colour[8];	/* 0xFFRRGGBB, left to right */
} rmlook_deco_t;

#define RMLOOK_RGB(r, g, b)	(0xFF000000U | (uint32_t) (r) << 16 | (uint32_t) (g) << 8 | (uint32_t) (b))

#endif
