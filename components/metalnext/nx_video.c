// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// Follows jnext's code in part (https://github.com/jorgegv/jnext at 5e92871, GPL-3.0-or-later), so the whole file is
// under jnext's licence. The parts that follow jnext: the sprites' anchors
// and relative sprites (sprites.cpp); whether the layer compositor follows jnext's decomposition or the VHDL's directly
// is UNSURE, so it is counted with them.
//
// MetalNext's picture: one framebuffer row from the machine's registers and memory as they are, each
// layer into a line buffer at its own width (the Next's 320 pixels; 640 for Layer 2's 640 mode and the 80-column
// tilemap), then the compositor, at 320 unless a 640-wide layer is on the row, into jnext's 640-wide row. The rules
// are the Next's as jnext implements them (5e92871; each cites the VHDL): video/renderer.cpp (rows, the
// compositor), layer2.cpp, tilemap.cpp, sprites.cpp, ula.cpp, palette.cpp. Written anew in C; the line-at-a-time
// shape is components/zxn's. For speed: a layer's buffer holds 0 where it is transparent (NR 0x14's colour and the
// layers' own transparency resolved as it is filled), absent layers read a buffer of zeros, the sprites are
// resolved again only when their attributes change, and each priority order has its own loop.
#include "nx.h"

#include <stddef.h>
#include <string.h>

#define RGB8_MASK	0x00E0E0C0u		// an ARGB's RRRGGGBB bits (renderer.cpp's kArgbRgb8Mask)

nx_t nx;

static inline uint8_t Expand3 (unsigned v)	{ return (uint8_t) ((v << 5) | (v << 2) | (v >> 1)); }

static inline uint32_t Rgb333ToArgb (unsigned r3, unsigned g3, unsigned b3)	// palette.cpp
{
	return 0xFF000000u | ((uint32_t) Expand3 (r3) << 16) | ((uint32_t) Expand3 (g3) << 8) | Expand3 (b3);
}

static inline unsigned R3 (uint32_t c)		{ return (c >> 21) & 7; }
static inline unsigned G3 (uint32_t c)		{ return (c >> 13) & 7; }
static inline unsigned B3 (uint32_t c)		{ return (c >> 5) & 7; }

// RRRGGGBB to ARGB as renderer.h's rrrgggbb_to_argb (NR 0x14's colour for the compositor's compare)
static inline uint32_t Rgb8ToArgb (uint8_t c)
{
	const unsigned b2 = c & 3;
	return 0xFF000000u | ((uint32_t) Expand3 ((c >> 5) & 7) << 16) | ((uint32_t) Expand3 ((c >> 2) & 7) << 8)
	       | (b2 << 6) | (b2 << 4) | (b2 << 2) | b2;
}

// NR 0x4A's fallback as the hardware makes it (renderer.cpp's fallback_to_argb: blue's 9th bit B1 | B0)
static inline uint32_t FallbackArgb (uint8_t c)
{
	const unsigned b2 = c & 3;
	return Rgb333ToArgb ((c >> 5) & 7, (c >> 2) & 7, (b2 << 1) | ((b2 >> 1) | (b2 & 1)));
}

static uint32_t s_PalVer = 1;			// RaspMetal: any palette entry changed (Layer 2's table)
void nx_palette_entry (int kind, int bank, int i)
{
	s_PalVer++;
	const uint16_t c = nx.pal[kind][bank][i];
	const unsigned r3 = (c >> 6) & 7, g3 = (c >> 3) & 7, b3 = c & 7;
	nx.argb[kind][bank][i] = Rgb333ToArgb (r3, g3, b3);
	nx.rgb8[kind][bank][i] = (uint8_t) ((r3 << 5) | (g3 << 2) | (b3 >> 1));	// palette.h's 8-bit compare form
}

void nx_palette_all (void)
{
	for (int k = 0; k < 4; k++)
		for (int b = 0; b < 2; b++)
			for (int i = 0; i < 256; i++)
				nx_palette_entry (k, b, i);
}

// ---- the line buffers (renderer.cpp's render_row): 0 where transparent

static uint32_t s_Ula[NX_FB_W], s_L2[NX_FB_W], s_Spr[320], s_Tm[NX_FB_W];
static uint8_t s_L2Prio[NX_FB_W], s_TmBelow[NX_FB_W];
static uint32_t s_Zero[NX_FB_W];
static uint8_t s_Zero8[NX_FB_W], s_One8[NX_FB_W];
static uint32_t s_Wide[4][NX_FB_W];			// 320-wide layers doubled, when the row is 640 wide
static uint8_t s_Wide8[2][NX_FB_W];
static uint32_t s_T14;					// NR 0x14's colour as the compositor compares it

static inline uint32_t T14 (uint32_t c)			// a colour, or 0 when it is NR 0x14's
{
	return (c & RGB8_MASK) == s_T14 ? 0 : c;
}

// ---- Layer 2 (layer2.cpp's render_scanline): SRAM at (bank + 16) * 16 KB, our layout's (page + 0x20) * 8 KB.
// Returns its width (320 or 640), 0 when absent from the row

// RaspMetal: Layer 2's 8-bit pixel straight to its colour (0: transparent) and its
// priority, for the palette, offset (NR 0x70) and transparent colour (NR 0x14) in force, made again when one of them
// changes; one look-up a pixel instead of the index's arithmetic and three tables (Next Point -6 % on the PC)
static struct { uint32_t ver; int second; uint8_t off, transp; uint32_t argb[256]; uint8_t prio[256]; } s_L2Lut;

static void L2Lut (void)
{
	const int second = nx.pal_second[NX_PAL_L2];
	if (s_L2Lut.ver == s_PalVer && s_L2Lut.second == second && s_L2Lut.off == nx.l2_pal_off
	    && s_L2Lut.transp == nx.transp_rgb)
	{
		return;
	}
	s_L2Lut.ver = s_PalVer;
	s_L2Lut.second = second;
	s_L2Lut.off = nx.l2_pal_off;
	s_L2Lut.transp = nx.transp_rgb;
	for (int p = 0; p < 256; p++)
	{
		const uint8_t i = (uint8_t) ((((p >> 4) + nx.l2_pal_off) << 4) | (p & 0x0F));
		const bool clear = nx.rgb8[NX_PAL_L2][second][i] == nx.transp_rgb;
		s_L2Lut.argb[p] = clear ? 0 : nx.argb[NX_PAL_L2][second][i];
		s_L2Lut.prio[p] = clear ? 0 : (nx.pal_prio[NX_PAL_L2][second][i] & 2) != 0;	// palette.h: priority bit 1
	}
}

static int Layer2Span (int row, int xa, int xb, bool clear)	// columns xa to xb - 1 of the row, as the registers now
{
	const int second = nx.pal_second[NX_PAL_L2];
	const uint8_t *rgb8 = nx.rgb8[NX_PAL_L2][second];
	const uint32_t *argb = nx.argb[NX_PAL_L2][second];
	const uint8_t *prio = nx.pal_prio[NX_PAL_L2][second];
	const nx_clip_t c = nx.l2_clip;
	const uint32_t base = (uint32_t) (nx.l2_bank + 16) * 16384u;
	const uint8_t *ram = nx.ram;
	const uint8_t pal_off = nx.l2_pal_off, transp = nx.transp_rgb;
	if (nx.l2_res == 0)					// 256 x 192, in the display
	{
		const int y = row - NX_DISP_Y;
		if (y < 0 || y >= 192 || y < c.y1 || y > c.y2)
		{
			return 0;
		}
		if (clear)
		{
			memset (s_L2, 0, 320 * sizeof s_L2[0]);
			memset (s_L2Prio, 0, 320);
		}
		const uint32_t line = base + (uint32_t) ((y + nx.l2_sy) % 192) * 256;
		const int xe = c.x2 > 255 ? 255 : c.x2;
		const int x1 = c.x1 > xa ? c.x1 : xa, x2 = xe < xb - 1 ? xe : xb - 1;
		L2Lut ();
		for (int x = x1; x <= x2; x++)
		{
			const uint8_t p = ram[(line + ((x + (nx.l2_sx & 0xFF)) & 0xFF)) & (NX_RAM_BYTES - 1)];
			const uint32_t v = s_L2Lut.argb[p];
			if (v != 0)
			{
				s_L2[32 + x] = v;
				s_L2Prio[32 + x] = s_L2Lut.prio[p];
			}
		}
		return 320;
	}
	if (row < c.y1 || row > c.y2)
	{
		return 0;
	}
	const int cx1 = c.x1 << 1, cx2 = (c.x2 << 1) | 1;	// 320 and 640 modes: the clip in 2-pixel steps
	const int xe = cx2 > 319 ? 319 : cx2;
	const int x1 = cx1 > xa ? cx1 : xa, x2 = xe < xb - 1 ? xe : xb - 1;
	const uint32_t col0 = base + (uint8_t) (row + nx.l2_sy);
	const int scroll = nx.l2_sx & 0x1FF;
	if (nx.l2_res == 1)					// 320 x 256 at 8 bits, column by column
	{
		if (clear)
		{
			memset (s_L2, 0, 320 * sizeof s_L2[0]);
			memset (s_L2Prio, 0, 320);
		}
		L2Lut ();
		for (int x = x1; x <= x2; x++)
		{
			int sx = x + scroll;
			sx = sx >= 320 ? sx - 320 : sx;
			const uint8_t p = ram[(col0 + (uint32_t) sx * 256) & (NX_RAM_BYTES - 1)];
			const uint32_t v = s_L2Lut.argb[p];
			if (v != 0)
			{
				s_L2[x] = v;
				s_L2Prio[x] = s_L2Lut.prio[p];
			}
		}
		return 320;
	}
	if (clear)						// 640 x 256 at 4 bits: a byte two pixels
	{
		memset (s_L2, 0, NX_FB_W * sizeof s_L2[0]);
		memset (s_L2Prio, 0, NX_FB_W);
	}
	for (int col = x1; col <= x2; col++)
	{
		int sx = col + scroll;
		sx = sx >= 320 ? sx - 320 : sx;
		const uint8_t p = ram[(col0 + (uint32_t) sx * 256) & (NX_RAM_BYTES - 1)];
		const uint8_t i0 = (uint8_t) ((pal_off << 4) | (p >> 4)), i1 = (uint8_t) ((pal_off << 4) | (p & 0x0F));
		if (rgb8[i0] != transp)
		{
			s_L2[2 * col] = argb[i0];
			s_L2Prio[2 * col] = (prio[i0] & 2) != 0;
		}
		if (rgb8[i1] != transp)
		{
			s_L2[2 * col + 1] = argb[i1];
			s_L2Prio[2 * col + 1] = (prio[i1] & 2) != 0;
		}
	}
	return 640;
}

// Layer 2's bank and scroll changed within a row's own line (jnext's layer2.cpp, GH #270, after layer2.vhd): a write
// at raw hc h is first used for source column h - c_min_hactive + 2 (+ 32 at 320 and 640: their wide counter), the
// columns before it drawn as before the write; one after the display's end waits for the next line. Each entry
// holds the registers as they were before its write

#define L2REG_LOG 512

static struct { uint32_t mc; uint8_t bank, sy; uint16_t sx; } s_L2Reg[L2REG_LOG];
static unsigned s_L2RegN;

void nx_l2_reg_write (uint32_t mc)
{
	if (s_L2RegN < L2REG_LOG)
	{
		s_L2Reg[s_L2RegN].mc = mc;
		s_L2Reg[s_L2RegN].bank = nx.l2_bank;
		s_L2Reg[s_L2RegN].sx = nx.l2_sx;
		s_L2Reg[s_L2RegN].sy = nx.l2_sy;
		s_L2RegN++;
	}
}

static int Layer2Row (int row)
{
	const uint32_t line_mc = (uint32_t) (row + (int) nx.min_vactive - 32) * nx.mcpl;
	unsigned keep = 0;
	for (unsigned i = 0; i < s_L2RegN; i++)		// changes before this row's line: the whole row's
	{
		if (s_L2Reg[i].mc >= line_mc) s_L2Reg[keep++] = s_L2Reg[i];
	}
	s_L2RegN = keep;
	if (!nx.l2_on)
	{
		return 0;
	}
	if (s_L2RegN == 0)
	{
		return Layer2Span (row, 0, 1 << 20, true);
	}
	const uint8_t bank = nx.l2_bank, sy = nx.l2_sy;
	const uint16_t sx = nx.l2_sx;
	const int first = (int) nx.hc_ula_zero + 11 - (nx.l2_res == 0 ? 2 : 34);	// raw hc - this: the first column
	int from = 0, w = 0;
	for (unsigned i = 0; i <= s_L2RegN; i++)
	{
		int to = 1 << 20;
		if (i < s_L2RegN)
		{
			nx.l2_bank = s_L2Reg[i].bank;		// the registers before write i
			nx.l2_sx = s_L2Reg[i].sx;
			nx.l2_sy = s_L2Reg[i].sy;
			to = (int) ((s_L2Reg[i].mc - line_mc) / 4) - first;
		}
		else
		{
			nx.l2_bank = bank;
			nx.l2_sx = sx;
			nx.l2_sy = sy;
		}
		to = to > from ? to : from;
		const int r = Layer2Span (row, from, to, i == 0);
		if (i == 0) w = r;
		from = to;
	}
	return w;
}

// ---- the tilemap (tilemap.cpp's render_scanline, render_tiles_): from the BRAMs

// banks 5 and 7 as the video sees them: the BRAMs on the Next, SRAM pages 0x0A and 0x0E otherwise (ula.cpp's
// fetch_vram_bank, tilemap.cpp's fetch)
static inline uint8_t Bank5 (unsigned off)
{
	return nx.rom_in_sram ? nx.bram5[off & 0x3FFF] : nx.ram[10u * 8192u + (off & 0x3FFF)];
}

static inline uint8_t Bank7 (unsigned off)
{
	return nx.rom_in_sram ? nx.bram7[off & 0x1FFF] : nx.ram[14u * 8192u + (off & 0x3FFF)];
}

static inline uint8_t TmByte (uint32_t a)
{
	return (a & NX_BANK7) ? Bank7 (a & 0x1FFF) : Bank5 (a & 0x3FFF);
}

// The tilemap's bytes as fetched (jnext's tilemap.cpp, GH #362, after tilemap.vhd 226-231): each group of 8 output
// pixels is fetched one character ahead on the line being drawn, at raw hc c_min_hactive - 31 + 8 x (group - 1) (4 at
// 80 columns), its map entry and definition bytes at that one instant. A byte of bank 5 or 7 written in the row's line
// after a group's fetch is seen from the next group on (Scramble Next's bottom row). The log keeps each write's
// byte before it (old) and, while a row is drawn, after it (cur)

#define TM_LOG 4096

static struct { uint8_t *p; uint32_t mc; uint8_t old, cur; } s_TmLog[TM_LOG];
static unsigned s_TmLogN;

void nx_tm_write (uint8_t *p, uint8_t old, uint32_t mc)
{
	const int row = (int) (mc / nx.mcpl) - ((int) nx.min_vactive - 32);
	if (row >= 0 && row <= 256 && s_TmLogN < TM_LOG)	// a row's line, or the first cycles after the last row's
	{
		s_TmLog[s_TmLogN].p = p;
		s_TmLog[s_TmLogN].mc = mc;
		s_TmLog[s_TmLogN].old = old;
		s_TmLogN++;
	}
}

static uint32_t s_TmLineMc;			// the row's line
static unsigned s_TmRedo, s_TmEnd;		// the row's writes after its first fetch: s_TmRedo.. still undone

static inline uint32_t TmFetchMc (int group)	// group's fetch, master cycles into the frame
{
	const int h = (int) nx.hc_ula_zero + 11 - 31 + (nx.tm_80col ? 4 : 8) * (group - 1);
	return s_TmLineMc + 4u * (uint32_t) (h < 0 ? 0 : h);
}

static void TmAsFetchedStart (int y)		// the row's writes after its first fetch undone (newest first)
{
	s_TmLineMc = (uint32_t) (y + (int) nx.min_vactive - 32) * nx.mcpl;
	unsigned keep = 0;
	for (unsigned i = 0; i < s_TmLogN; i++)		// writes before this row's line: seen by it and the rows after
	{
		if (s_TmLog[i].mc >= s_TmLineMc) s_TmLog[keep++] = s_TmLog[i];
	}
	s_TmLogN = keep;
	const uint32_t first = TmFetchMc (0);
	unsigned i0 = 0;
	while (i0 < s_TmLogN && s_TmLog[i0].mc < first + 4) i0++;
	s_TmRedo = i0;
	s_TmEnd = s_TmLogN;
	for (unsigned i = s_TmEnd; i-- > i0; )
	{
		s_TmLog[i].cur = *s_TmLog[i].p;
		*s_TmLog[i].p = s_TmLog[i].old;
	}
}

static inline void TmAsFetchedTo (int group)	// the writes made by group's fetch put back
{
	const uint32_t t = TmFetchMc (group);
	while (s_TmRedo < s_TmEnd && s_TmLog[s_TmRedo].mc < t + 4)	// by the fetch's pixel (hc): seen (jnext's tags)
	{
		*s_TmLog[s_TmRedo].p = s_TmLog[s_TmRedo].cur;
		s_TmRedo++;
	}
}

static void TmAsWritten (void)			// the rest put back
{
	while (s_TmRedo < s_TmEnd)
	{
		*s_TmLog[s_TmRedo].p = s_TmLog[s_TmRedo].cur;
		s_TmRedo++;
	}
}

// Its width (320, or 640 with 80 columns), 0 when off. s_TmBelow: 1 where an opaque pixel goes below the ULA
static int TilemapRow (int y)
{
	if (!nx.tm_on)
	{
		return 0;
	}
	const int width = nx.tm_80col ? 640 : 320;
	const nx_clip_t c = nx.tm_clip;
	TmAsFetchedStart (y);
	if (y < c.y1 || y > c.y2)
	{
		memset (s_Tm, 0, (size_t) width * sizeof s_Tm[0]);
		memset (s_TmBelow, 0, (size_t) width);
		TmAsWritten ();
		return width;
	}
	// the clip in the row's pixels (in 320 coordinates, 2-pixel steps: x1 * 2 to x2 * 2 + 1)
	int lo = c.x1 * 2, hi = c.x2 * 2 + 1;
	if (width == 640)
	{
		lo *= 2;
		hi = hi * 2 + 1;
	}
	if (hi > width - 1)
	{
		hi = width - 1;
	}
	// RaspMetal (Next Point on the 3B+: the row 2.9 ms a frame): every pixel from lo to hi written below, a
	// transparent one as 0 (it was cleared first), so only the clip's outside is cleared now
	if (lo > 0)
	{
		memset (s_Tm, 0, (size_t) (lo < width ? lo : width) * sizeof s_Tm[0]);
		memset (s_TmBelow, 0, (size_t) (lo < width ? lo : width));
	}
	if (hi < width - 1)
	{
		const int from = hi + 1 > 0 ? hi + 1 : 0;
		memset (s_Tm + from, 0, (size_t) (width - from) * sizeof s_Tm[0]);
		memset (s_TmBelow + from, 0, (size_t) (width - from));
	}
	const int sy = (y + nx.tm_sy) & 0xFF, tile_row = sy >> 3, py = sy & 7;
	const int per_row = nx.tm_80col ? 80 : 40;
	const int entry = nx.tm_force_attr ? 1 : 2;
	const uint32_t *pal = nx.argb[NX_PAL_TM][nx.pal_second[NX_PAL_TM] ? 1 : 0];
	const bool text = nx.tm_text;
	const uint8_t transp = nx.tm_transp;
	const bool hot = s_TmRedo < s_TmEnd;		// written in its line after its first fetch: drawn group by group
	int ax = lo <= hi ? (lo + nx.tm_sx) % width : 0;	// RaspMetal: (p + scroll) % width, kept as p moves
	for (int p = lo; p <= hi; )
	{
		const int col = ax >> 3, px0 = ax & 7;
		int n = 8 - px0;
		if (hot)
		{
			if (n > 8 - (p & 7)) n = 8 - (p & 7);
			TmAsFetchedTo (p >> 3);
		}
		if (n > hi - p + 1)
		{
			n = hi - p + 1;
		}
		const uint32_t map = nx.tm_map_base + (uint32_t) ((tile_row * per_row + col) * entry);
		const uint8_t tile = TmByte (map);
		const uint8_t attr = nx.tm_force_attr ? nx.tm_default_attr : TmByte (map + 1);
		const uint32_t *tile_pal;
		bool xm = false, ym = false, rotate = false, ula_over = attr & 1;
		if (text)
		{
			tile_pal = pal + (((attr >> 1) & 0x7F) << 1);
		}
		else
		{
			tile_pal = pal + (((attr >> 4) & 0x0F) << 4);
			xm = attr & 8;
			ym = attr & 4;
			rotate = attr & 2;
		}
		unsigned full = tile;
		if (nx.tm_512)
		{
			full |= (attr & 1) ? 0x100 : 0;
			ula_over = false;
		}
		const uint8_t below = nx.tm_over_ula ? 0 : (ula_over || nx.tm_512);
		const bool xm_eff = xm ^ rotate;
		uint8_t px8[8];					// the tile's row, 8 colour indexes (16: transparent)
		bool blank = false;				// RaspMetal: a row all transparent, written as 0
		if (text)
		{
			const uint8_t bits = TmByte (nx.tm_def_base + full * 8 + (unsigned) py);
			for (int k = 0; k < 8; k++) px8[k] = (bits >> (7 - k)) & 1;
		}
		else
		{
			const int py_eff = ym ? 7 - py : py;
			if (!rotate)
			{
				const uint32_t b = nx.tm_def_base + full * 32 + (unsigned) py_eff * 4;
				for (int k = 0; k < 4; k++)
				{
					const uint8_t v = TmByte (b + (uint32_t) k);
					px8[2 * k] = v >> 4;
					px8[2 * k + 1] = v & 0x0F;
				}
				blank = transp < 16 && px8[0] == transp && px8[1] == transp && px8[2] == transp && px8[3] == transp
					&& px8[4] == transp && px8[5] == transp && px8[6] == transp && px8[7] == transp;
				if (xm_eff)
				{
					for (int k = 0; k < 4; k++)
					{
						const uint8_t t = px8[k];
						px8[k] = px8[7 - k];
						px8[7 - k] = t;
					}
				}
			}
			else
			{
				for (int k = 0; k < 8; k++)		// the rotation's swap
				{
					const int ex = py_eff, ey = xm_eff ? 7 - k : k;
					const uint8_t b = TmByte (nx.tm_def_base + full * 32 + (unsigned) ey * 4 + (unsigned) (ex >> 1));
					px8[k] = (ex & 1) == 0 ? b >> 4 : b & 0x0F;
				}
			}
			for (int k = 0; k < 8 && !blank; k++)
			{
				if (px8[k] == transp) px8[k] = 16;
			}
		}
		uint32_t *tm = s_Tm + p;
		uint8_t *tb = s_TmBelow + p;
		const uint8_t *px = px8 + px0;
		if (blank)
		{
			memset (tm, 0, (size_t) n * sizeof tm[0]);
			memset (tb, 0, (size_t) n);
		}
		else if (text)					// text mode: NR 0x14 applies
		{
			for (int k = 0; k < n; k++)
			{
				const uint8_t i = px[k];
				tm[k] = i == 16 ? 0 : T14 (tile_pal[i]);
				tb[k] = i == 16 ? 0 : below;
			}
		}
		else
		{
			for (int k = 0; k < n; k++)
			{
				const uint8_t i = px[k];
				tm[k] = i == 16 ? 0 : tile_pal[i];
				tb[k] = i == 16 ? 0 : below;
			}
		}
		p += n;
		ax += n;
		if (ax >= width)
		{
			ax -= width;
		}
	}
	TmAsWritten ();
	return width;
}

// ---- sprites (sprites.cpp's render_scanline, resolve_relative, render_sprite_scanline)

typedef struct
{
	bool type1, h4bit, visible, rotate, xm, ym;
	int x, y;
	uint8_t pattern, pal, xs, ys;
} nx_anchor_t;

typedef struct { uint8_t b[5]; } nx_spr_t;

static inline bool SprExt (const nx_spr_t *s)	{ return (s->b[3] & 0x40) != 0; }
static inline int SprX (const nx_spr_t *s)	{ return ((s->b[2] & 1) << 8) | s->b[0]; }
static inline int SprY (const nx_spr_t *s)	{ return ((SprExt (s) ? (s->b[4] & 1) : 0) << 8) | s->b[1]; }
static inline bool Spr4 (const nx_spr_t *s)	{ return SprExt (s) && (s->b[4] & 0x80); }
static inline unsigned SprXs (const nx_spr_t *s){ return SprExt (s) ? (s->b[4] >> 3) & 3 : 0; }
static inline unsigned SprYs (const nx_spr_t *s){ return SprExt (s) ? (s->b[4] >> 1) & 3 : 0; }
static inline uint8_t SprPattern (const nx_spr_t *s)
{
	return (uint8_t) (((s->b[3] & 0x3F) << 1) | ((SprExt (s) && Spr4 (s)) ? (s->b[4] >> 6) & 1 : 0));
}

static void UpdateAnchor (nx_anchor_t *a, const nx_spr_t *s)
{
	a->type1 = SprExt (s) && (s->b[4] & 0x20);
	a->h4bit = SprExt (s) && (s->b[4] & 0x80);
	a->visible = s->b[3] & 0x80;
	a->x = SprX (s);
	a->y = SprY (s);
	a->pattern = SprPattern (s);
	a->pal = s->b[2] >> 4;
	a->rotate = a->type1 && (s->b[2] & 2);
	a->xm = a->type1 && (s->b[2] & 8);
	a->ym = a->type1 && (s->b[2] & 4);
	a->xs = a->type1 ? (uint8_t) SprXs (s) : 0;
	a->ys = a->type1 ? (uint8_t) SprYs (s) : 0;
}

static nx_spr_t ResolveRelative (const nx_spr_t *r, const nx_anchor_t *a)
{
	nx_spr_t e;
	int8_t ox = (int8_t) (a->rotate ? r->b[1] : r->b[0]);
	int8_t oy = (int8_t) (a->rotate ? r->b[0] : r->b[1]);
	if (a->rotate ^ a->xm)
	{
		ox = (int8_t) -ox;
	}
	if (a->ym)
	{
		oy = (int8_t) -oy;
	}
	const int fx = (a->x + ((int) ox << a->xs)) & 0x1FF;
	const int fy = (a->y + ((int) oy << a->ys)) & 0x1FF;
	const uint8_t pal = (r->b[2] & 1) ? (uint8_t) (((r->b[2] >> 4) + a->pal) & 0x0F) : (uint8_t) (r->b[2] >> 4);
	bool rxm, rym;
	if (a->rotate)
	{
		rxm = ((r->b[2] >> 2) & 1) ^ ((r->b[2] >> 1) & 1);
		rym = ((r->b[2] >> 3) & 1) ^ ((r->b[2] >> 1) & 1);
	}
	else
	{
		rxm = r->b[2] & 8;
		rym = r->b[2] & 4;
	}
	const bool rrot = r->b[2] & 2;
	bool exm, eym, erot;
	if (a->type1)
	{
		exm = a->xm ^ rxm;
		eym = a->ym ^ rym;
		erot = a->rotate ^ rrot;
	}
	else
	{
		exm = r->b[2] & 8;
		eym = r->b[2] & 4;
		erot = rrot;
	}
	uint8_t pat = (uint8_t) (((r->b[3] & 0x3F) << 1) | ((r->b[4] >> 5) & 1));
	if (r->b[4] & 1)
	{
		pat = (uint8_t) ((pat + a->pattern) & 0x7F);
	}
	const unsigned xs = a->type1 ? a->xs : SprXs (r), ys = a->type1 ? a->ys : SprYs (r);
	e.b[0] = (uint8_t) fx;
	e.b[1] = (uint8_t) fy;
	e.b[2] = (uint8_t) ((pal << 4) | (exm ? 8 : 0) | (eym ? 4 : 0) | (erot ? 2 : 0) | ((fx >> 8) & 1));
	e.b[3] = (uint8_t) (((a->visible && (r->b[3] & 0x80)) ? 0x80 : 0) | 0x40 | ((pat >> 1) & 0x3F));
	e.b[4] = (uint8_t) ((a->h4bit ? 0x80 : 0) | ((pat & 1) << 6) | (xs << 3) | (ys << 1) | ((fy >> 8) & 1));
	return e;
}

// the attributes resolved (relative sprites onto their anchors), the visible ones listed in drawing order
static nx_spr_t s_Res[128];
static uint8_t s_Vis[128];
static uint16_t s_VisY[128], s_VisH[128];		// each visible one's first line and height
static int s_NVis;
static int s_SprLo = 320, s_SprHi = -1;		// the span the last row's sprites drew in s_Spr

static void SpritesResolve (void)
{
	nx_anchor_t a;
	memset (&a, 0, sizeof a);
	for (int i = 0; i < 128; i++)
	{
		const nx_spr_t *s = (const nx_spr_t *) nx.spr_attr[i];
		if (SprExt (s) && (s->b[4] & 0xC0) == 0x40)	// relative
		{
			s_Res[i] = ResolveRelative (s, &a);
		}
		else
		{
			s_Res[i] = *s;
			UpdateAnchor (&a, s);
		}
	}
	s_NVis = 0;
	for (int k = 0; k < 128; k++)
	{
		const int i = nx.spr_zero_on_top ? 127 - k : k;
		if (s_Res[i].b[3] & 0x80)
		{
			s_VisY[s_NVis] = (uint16_t) SprY (&s_Res[i]);
			s_VisH[s_NVis] = (uint16_t) (16 << SprYs (&s_Res[i]));
			s_Vis[s_NVis++] = (uint8_t) i;
		}
	}
	nx.spr_dirty = false;
}

static bool SpriteOne (const nx_spr_t *s, int y, int cxs, int cxe, const uint32_t *pal)
{
	const unsigned xs = SprXs (s), ys = SprYs (s);
	const int h = 16 << ys, w = 16 << xs;
	const int yo = (y - SprY (s)) & 0x1FF;
	if (yo >= h)
	{
		return false;
	}
	const int prow = yo >> ys;
	const int yi = (s->b[2] & 4) ? 15 - prow : prow;
	const bool rot = s->b[2] & 2, xm_eff = ((s->b[2] & 8) != 0) ^ rot;
	const uint8_t pat = SprPattern (s), pal_off = s->b[2] >> 4;
	const bool four = Spr4 (s);
	const int sx0 = SprX (s);
	const uint8_t transp = nx.spr_transp;
	bool drew = false;
	for (int col = 0; col < w; col++)
	{
		const int x = (sx0 + col) & 0x1FF;
		if (x >= 320 || x < cxs || x > cxe)
		{
			continue;
		}
		const int pc = col >> xs;
		int px = xm_eff ? 15 - pc : pc, py = yi;
		if (rot)
		{
			const int t = px;
			px = py;
			py = t;
		}
		uint8_t v;
		if (!four)
		{
			v = nx.spr_pat[(((pat >> 1) << 8) | (py << 4) | px) & 0x3FFF];
			if (v == transp)
			{
				continue;
			}
			v = (uint8_t) ((((v >> 4) + pal_off) << 4) | (v & 0x0F));
		}
		else
		{
			const uint8_t raw = nx.spr_pat[(((pat >> 1) << 8) | ((pat & 1) << 7) | (py << 3) | (px >> 1)) & 0x3FFF];
			const uint8_t n = (px & 1) == 0 ? raw >> 4 : raw & 0x0F;
			if (n == (transp & 0x0F))
			{
				continue;
			}
			v = (uint8_t) ((pal_off << 4) | n);
		}
		s_Spr[x] = pal[v];
		if (x < s_SprLo) s_SprLo = x;
		if (x > s_SprHi) s_SprHi = x;
		drew = true;
	}
	return drew;
}

static int SpritesRow (int y)				// 320 when any sprite drew in the row, else 0
{
	if (s_SprHi >= s_SprLo)
	{
		memset (s_Spr + s_SprLo, 0, (size_t) (s_SprHi - s_SprLo + 1) * sizeof s_Spr[0]);
		s_SprLo = 320;
		s_SprHi = -1;
	}
	if (!nx.spr_on)
	{
		return 0;
	}
	if (nx.spr_dirty)
	{
		SpritesResolve ();
	}
	const nx_clip_t c = nx.spr_clip;
	int cxs, cxe, cys, cye;
	if (nx.spr_over_border)
	{
		if (!nx.spr_border_clip)
		{
			cxs = 0; cxe = 319; cys = 0; cye = 255;
		}
		else
		{
			cxs = c.x1 * 2; cxe = c.x2 * 2 + 1; cys = c.y1; cye = c.y2;
		}
	}
	else
	{
		cxs = ((((c.x1 >> 5) & 7) + 1) << 5) | (c.x1 & 0x1F);
		cxe = ((((c.x2 >> 5) & 7) + 1) << 5) | (c.x2 & 0x1F);
		cys = ((((c.y1 >> 5) & 7) + 1) << 5) | (c.y1 & 0x1F);
		cye = ((((c.y2 >> 5) & 7) + 1) << 5) | (c.y2 & 0x1F);
	}
	if (y < cys || y > cye || (!nx.spr_over_border && y >= 224))
	{
		return 0;
	}
	const uint32_t *pal = nx.argb[NX_PAL_SPR][nx.pal_second[NX_PAL_SPR] ? 1 : 0];
	bool any = false;
	for (int k = 0; k < s_NVis; k++)
	{
		if ((unsigned) ((y - s_VisY[k]) & 0x1FF) < s_VisH[k])
		{
			any |= SpriteOne (&s_Res[s_Vis[k]], y, cxs, cxe, pal);
		}
	}
	return any ? 320 : 0;
}

// ---- the bytes the ULA fetched (jnext's memory/attribute_mux.h)
// A write by the 3.5 MHz CPU into a screen's bytes (bank 5's or 7's first 6,912) is logged with the master cycle it
// landed at; a row is drawn with each of its bytes as it was when the ULA fetched it, for programs that rewrite the
// screen behind the beam (multicolour engines such as Nirvana): in 7 MHz pixels from the ULA's origin
// (c_min_hactive - 12), a pixel byte at 8 x column + 10 (odd columns 6), an attribute at 8 x column + 12 (odd 8)

#define ULA_LOG 8192

// Layer 2's bytes as it fetched them (jnext's sram_beam_log.h, GH #362; layer2.vhd): Layer 2 fetches each pixel as the
// beam reaches it, at raw hc c_min_hactive + x in 256 x 192 (c_min_hactive - 32 + x at 320 and 640), so a write made in
// a row's own line after its pixel's fetch is seen only in the next frame. A row is drawn when its line has ended:
// the writes made in that line to its bytes after their fetch are put back for its draw (written while the line
// is one Layer 2 shows; older ones dropped as each row is drawn)

#define L2_LOG 4096

static struct { uint8_t *p; uint32_t mc; uint8_t old; } s_L2Log[L2_LOG];
static unsigned s_L2LogN;

void nx_l2_write (uint8_t *p, uint8_t old, uint32_t mc)
{
	const int row = (int) (mc / nx.mcpl) - ((int) nx.min_vactive - 32);
	if (row < (nx.l2_res == 0 ? NX_DISP_Y : 0) || row >= (nx.l2_res == 0 ? NX_DISP_Y + 192 : 256)) return;
	if (s_L2LogN < L2_LOG)
	{
		s_L2Log[s_L2LogN].p = p;
		s_L2Log[s_L2LogN].mc = mc;
		s_L2Log[s_L2LogN].old = old;
		s_L2LogN++;
	}
}

static uint8_t *s_L2UndoP[L2_LOG];
static uint8_t s_L2UndoV[L2_LOG];
static unsigned s_L2UndoN;

static void L2AsFetched (int row)		// row's bytes written in its line after their fetch put back as fetched
{
	s_L2UndoN = 0;
	if (s_L2LogN == 0) return;
	const uint32_t line_mc = (uint32_t) (row + (int) nx.min_vactive - 32) * nx.mcpl;
	unsigned keep = 0;
	for (unsigned i = 0; i < s_L2LogN; i++)		// writes before this row's line: seen by it and the rows after
	{
		if (s_L2Log[i].mc >= line_mc) s_L2Log[keep++] = s_L2Log[i];
	}
	s_L2LogN = keep;
	const uint8_t *const base = nx.ram + (size_t) (nx.l2_bank + 16) * 16384u;
	const int min_hactive = (int) nx.hc_ula_zero + 11;
	for (unsigned i = 0; i < s_L2LogN; i++)
	{
		const ptrdiff_t rel = s_L2Log[i].p - base;
		int fetch;					// the raw hc that fetches this byte in this row
		if (nx.l2_res == 0)
		{
			const int y = row - NX_DISP_Y;
			const ptrdiff_t line = (ptrdiff_t) ((y + nx.l2_sy) % 192) * 256;
			if (y < 0 || y >= 192 || rel < line || rel >= line + 256) continue;
			fetch = min_hactive + (int) (((rel - line) - (nx.l2_sx & 0xFF)) & 0xFF);
		}
		else
		{
			if (rel < 0 || rel >= 320 * 256 || (rel & 0xFF) != ((row + nx.l2_sy) & 0xFF)) continue;
			int x = (int) (rel >> 8) - (nx.l2_sx & 0x1FF);
			x = x < 0 ? x + 320 : x;
			fetch = min_hactive - 32 + x;
		}
		if ((int) ((s_L2Log[i].mc - line_mc) / 4) <= fetch) continue;	// written by its fetch: seen
		bool seen = false;
		for (unsigned k = 0; k < s_L2UndoN && !seen; k++) seen = s_L2UndoP[k] == s_L2Log[i].p;
		if (seen) continue;				// the first write after the fetch holds what was fetched
		s_L2UndoP[s_L2UndoN] = s_L2Log[i].p;
		s_L2UndoV[s_L2UndoN++] = *s_L2Log[i].p;
		*s_L2Log[i].p = s_L2Log[i].old;
	}
}

static void L2AsWritten (void)
{
	for (unsigned k = 0; k < s_L2UndoN; k++) *s_L2UndoP[k] = s_L2UndoV[k];
	s_L2UndoN = 0;
}

static struct { uint8_t *p; uint32_t mc; uint8_t old; } s_UlaLog[ULA_LOG];
static unsigned s_UlaLogN;

static inline uint8_t *UlaBank (bool b7)
{
	return b7 ? (nx.rom_in_sram ? nx.bram7 : nx.ram + 14u * 8192u) : (nx.rom_in_sram ? nx.bram5 : nx.ram + 10u * 8192u);
}

void nx_ula_write (uint8_t *p, uint8_t old, uint32_t mc)
{
	const uint8_t *b5 = UlaBank (false), *b7 = UlaBank (true);
	if (((p >= b5 && p < b5 + 0x1B00) || (p >= b7 && p < b7 + 0x1B00)) && s_UlaLogN < ULA_LOG)
	{
		s_UlaLog[s_UlaLogN].p = p;
		s_UlaLog[s_UlaLogN].mc = mc;
		s_UlaLog[s_UlaLogN].old = old;
		s_UlaLogN++;
	}
}

void nx_ula_log_reset (void)			// at the frame's start (its master cycles start again)
{
	s_UlaLogN = 0;
	s_L2LogN = 0;
	s_L2RegN = 0;
	s_TmLogN = 0;
}

static uint8_t *s_UlaUndoP[ULA_LOG];
static uint8_t s_UlaUndoV[ULA_LOG];
static unsigned s_UlaUndoN;

// Row y's bytes written after their fetch put back as fetched (s_UlaUndo* holds the newer values to restore)
static void UlaAsFetched (int y, bool b7)
{
	s_UlaUndoN = 0;
	if (s_UlaLogN == 0) return;
	const uint32_t line_mc = (nx.min_vactive + (uint32_t) y) * nx.mcpl;
	const int origin = (int) nx.hc_ula_zero - 1;
	unsigned keep = 0;
	for (unsigned i = 0; i < s_UlaLogN; i++)		// writes before this row's line can't touch it or later rows
	{
		if (s_UlaLog[i].mc >= line_mc) s_UlaLog[keep++] = s_UlaLog[i];
	}
	s_UlaLogN = keep;
	const uint8_t *base = UlaBank (b7);
	for (unsigned i = 0; i < s_UlaLogN; i++)
	{
		if (s_UlaLog[i].p < base || s_UlaLog[i].p >= base + 0x1B00) continue;
		const unsigned off = (unsigned) (s_UlaLog[i].p - base);
		int col, d;
		if (off < 0x1800)
		{
			const int yy = (int) (((off >> 5) & 0xC0) | ((off >> 8) & 7) | ((off >> 2) & 0x38));
			if (yy != y) continue;
			col = (int) (off & 31);
			d = (col & 1) ? 6 : 10;
		}
		else
		{
			if ((int) ((off - 0x1800) / 32) != y / 8) continue;
			col = (int) ((off - 0x1800) & 31);
			d = (col & 1) ? 8 : 12;
		}
		if ((s_UlaLog[i].mc - line_mc) / 4 <= (uint32_t) (origin + col * 8 + d)) continue;	// by its fetch's pixel (hc):
										// seen (jnext's tags, in hc)
		bool seen = false;
		for (unsigned k = 0; k < s_UlaUndoN && !seen; k++) seen = s_UlaUndoP[k] == s_UlaLog[i].p;
		if (seen) continue;				// the first write after the fetch holds what was fetched
		s_UlaUndoP[s_UlaUndoN] = s_UlaLog[i].p;
		s_UlaUndoV[s_UlaUndoN++] = *s_UlaLog[i].p;
		*s_UlaLog[i].p = s_UlaLog[i].old;
	}
}

static void UlaAsWritten (void)
{
	for (unsigned k = 0; k < s_UlaUndoN; k++) *s_UlaUndoP[k] = s_UlaUndoV[k];
	s_UlaUndoN = 0;
}

// ---- the ULA (ula.cpp's render_scanline_in_bank, render_display_line, _hicolour, _hires, render_border_line,
// compute_ulanext_pixel; renderer.cpp's apply_lores and apply_ula_clip; lores.h): the screen from bank 5's BRAM (or
// bank 7's, the shadow screen, always the standard mode), in the mode port 0xFF's bits 2-0 choose (Timex's: 0 and 1
// the standard screen at 0x4000 or 0x6000, 2 and 3 hi-colour, 6 and 7 hi-res, the rest standard); its colours the
// standard ULA's, ULANext's (NR 0x43 bit 0, NR 0x42's format) or ULA+'s (NR 0x68 bit 3); scrolled by NR 0x26 and
// 0x27 (NR 0x68 bit 2 half a pixel); LoRes in its place (NR 0x15 bit 7: NR 0x6A, 0x32, 0x33). 320 wide, or 640 for
// hi-res and the half-pixel scroll

typedef struct { const uint32_t *pal; uint32_t bgnd; uint8_t fmt; bool next, plus, flash; } nx_ula_colours_t;

static nx_ula_colours_t UlaColours (void)
{
	nx_ula_colours_t c;
	c.pal = nx.argb[NX_PAL_ULA][nx.pal_second[NX_PAL_ULA] ? 1 : 0];
	c.next = nx.nr[0x43] & 1;
	c.plus = !c.next && (nx.nr[0x68] & 0x08);
	c.fmt = nx.nr[0x42];
	c.flash = nx.flash && !c.next && !c.plus;
	c.bgnd = FallbackArgb (nx.fallback);		// ULANext's "background" (select_bgnd): NR 0x4A's colour
	return c;
}

// ULANext's paper (zxula.vhd:492-529): 0x80 plus the bits above the ink's, or the background for other formats
static inline uint32_t UlaNextPaper (const nx_ula_colours_t *c, uint8_t attr)
{
	unsigned shift;
	switch (c->fmt)
	{
	case 0x01: shift = 1; break;
	case 0x03: shift = 2; break;
	case 0x07: shift = 3; break;
	case 0x0F: shift = 4; break;
	case 0x1F: shift = 5; break;
	case 0x3F: shift = 6; break;
	case 0x7F: shift = 7; break;
	default:   return c->bgnd;
	}
	return c->pal[0x80 | (attr >> shift)];
}

// An attribute's ink and paper; hires: Timex hi-res's (ULA+'s ink from its paper half)
static inline void UlaInkPaper (const nx_ula_colours_t *c, uint8_t attr, bool hires, uint32_t *ink, uint32_t *paper)
{
	if ((attr & 0x80) && c->flash)
	{
		attr = (uint8_t) ((attr & 0xC0) | ((attr & 7) << 3) | ((attr >> 3) & 7));
	}
	if (c->next)
	{
		*ink = c->pal[attr & c->fmt];
		*paper = UlaNextPaper (c, attr);
	}
	else if (c->plus)					// ULA+'s 64 colours at 0xC0 (palette.h's ULAP_BASE)
	{
		const unsigned pg = (attr >> 6) & 3;
		*ink = c->pal[0xC0 | (pg << 4) | (hires ? 8 : 0) | (attr & 7)];
		*paper = c->pal[0xC0 | (pg << 4) | 8 | ((attr >> 3) & 7)];
	}
	else
	{
		*ink = c->pal[((attr & 0x40) >> 3) | (attr & 7)];
		*paper = c->pal[0x10 | ((attr & 0x40) >> 3) | ((attr >> 3) & 7)];
	}
	*ink = T14 (*ink);
	*paper = T14 (*paper);
}

// The border's colour: the paper of attribute (b << 3) | b; in hi-res the paper of its attribute
static uint32_t UlaBorder (const nx_ula_colours_t *c, bool hires)
{
	const unsigned p = (nx.port_ff >> 3) & 7;
	const uint8_t attr = hires ? (uint8_t) (0x40 | ((~p & 7) << 3) | p) : (uint8_t) (((nx.border & 7) << 3) | (nx.border & 7));
	if (c->next) return T14 (c->fmt == 0xFF ? c->bgnd : c->pal[0x80 | ((attr >> 3) & 7)]);
	uint32_t ink, paper;
	UlaInkPaper (c, attr, hires, &ink, &paper);
	return paper;
}

// zxula.vhd:192-207: the scrolled row, mod 192 as the hardware folds it
static inline int UlaFoldY (int y, unsigned sy)
{
	const int s = (y & 0x1FF) + (int) sy;
	if (((s >> 7) & 3) == 3) return s & 0x7F;
	if ((s >> 8) & 1 || ((s >> 6) & 3) == 3) return ((((s >> 6) & 3) + 1) & 3) << 6 | (s & 0x3F);
	return s & 0xFF;
}

static inline unsigned UlaPixelOffset (int y)	{ return (unsigned) (((y & 0xC0) << 5) | ((y & 0x07) << 8) | ((y & 0x38) << 2)); }

static uint32_t s_UlaSrc[512];				// a row's pixels before the scroll: 256, or hi-res's 512

// LoRes in the ULA's place (lores.h: 128 x 96, a byte a pixel; Radastan's 4 bits), over the clip window's pixels
static void LoresRow (int y, int w)
{
	const uint8_t r6a = nx.nr[0x6A];
	const bool radastan = r6a & 0x20, dfile = (nx.port_ff & 1) != ((r6a & 0x10) != 0);
	const bool plus = (nx.nr[0x68] & 0x08) && !(nx.nr[0x43] & 1);
	const unsigned off = r6a & 0x0F, sx = nx.nr[0x32];
	const unsigned yp = ((unsigned) y + nx.nr[0x33]) & 0x1FF;
	unsigned hi = (yp >> 6) & 3;
	if (yp >= 192) hi = (hi + 1) & 3;
	const unsigned ly = (hi << 6) | (yp & 0x3F);
	const uint32_t *pal = nx.argb[NX_PAL_ULA][nx.pal_second[NX_PAL_ULA] ? 1 : 0];
	const nx_clip_t c = nx.ula_clip;
	const int x2 = c.x2 > 255 ? 255 : c.x2;
	for (int x = c.x1; x <= x2; x++)
	{
		const unsigned lx = ((unsigned) x + sx) & 0xFF;
		uint8_t px;
		if (radastan)
		{
			const uint8_t d = Bank5 ((dfile ? 0x2000u : 0u) | ((ly >> 1) << 6) | (lx >> 2));
			const unsigned h = plus ? 0x0C | (off & 3) : off;
			px = (uint8_t) ((h << 4) | ((lx & 2) ? (d & 0x0F) : (d >> 4)));
		}
		else
		{
			const unsigned pre = ((ly >> 1) << 7) | (lx >> 1);
			unsigned top = (pre >> 11) & 7;
			if (ly >= 96) top = (top + 1) & 7;
			const uint8_t d = Bank5 (((top << 11) | (pre & 0x7FF)) & 0x3FFF);
			px = (uint8_t) (((((d >> 4) + off) & 0x0F) << 4) | (d & 0x0F));
		}
		const uint32_t argb = T14 (pal[px]);
		if (w == 640) s_Ula[NX_DISP_X + 2 * x] = s_Ula[NX_DISP_X + 2 * x + 1] = argb;
		else s_Ula[32 + x] = argb;
	}
}

static int UlaRowBytes (int row);

static int UlaRow (int row)
{
	const int y = row - NX_DISP_Y;
	const bool b7 = nx.ula_bank7;
	const int mode = b7 ? 0 : nx.port_ff & 7;
	// the beam's own fetches (a multicolour engine's writes) in the standard screen 0, unscrolled
	const bool as_fetched = y >= 0 && y < 192 && (mode == 0 || mode == 4 || mode == 5) && nx.nr[0x26] == 0
				&& nx.nr[0x27] == 0 && !(nx.nr[0x68] & 4) && !(nx.nr[0x15] & 0x80);
	if (as_fetched) UlaAsFetched (y, b7);
	const int w = UlaRowBytes (row);
	if (as_fetched) UlaAsWritten ();
	return w;
}

static int UlaRowBytes (int row)
{
	const nx_ula_colours_t c = UlaColours ();
	const bool b7 = nx.ula_bank7;
	const int mode = b7 ? 0 : nx.port_ff & 7;
	const bool hires = mode >= 6, hicolour = mode == 2 || mode == 3;
	const bool fine = nx.nr[0x68] & 4;
	const int w = hires || fine ? 640 : 320;
	const int dx = w == 640 ? NX_DISP_X : 32;		// the display's left edge in the row
	const uint32_t border = UlaBorder (&c, hires);
	const int y = row - NX_DISP_Y;
	if (y < 0 || y >= 192)
	{
		for (int x = 0; x < w; x++) s_Ula[x] = border;
		return w;
	}
	for (int x = 0; x < dx; x++)
	{
		s_Ula[x] = s_Ula[w - 1 - x] = border;
	}
	const nx_clip_t cl = nx.ula_clip;
	const int dw = w == 640 ? 512 : 256;
	if (y < cl.y1 || y > cl.y2)
	{
		memset (s_Ula + dx, 0, (size_t) dw * sizeof s_Ula[0]);
		return w;
	}
	if (nx.nr[0x15] & 0x80)					// LoRes: the clip window's pixels, the rest clear
	{
		memset (s_Ula + dx, 0, (size_t) dw * sizeof s_Ula[0]);
		LoresRow (y, w);
		return w;
	}

	// the row's source pixels, unscrolled
	const int ey = UlaFoldY (y, nx.nr[0x27]);
	const unsigned poff = UlaPixelOffset (ey);
	if (hires)
	{
		uint32_t ink, paper;
		const unsigned p = (nx.port_ff >> 3) & 7;
		UlaInkPaper (&c, (uint8_t) (0x40 | ((~p & 7) << 3) | p), true, &ink, &paper);
		for (int col = 0; col < 32; col++)
		{
			const uint8_t b0 = Bank5 (poff + (unsigned) col), b1 = Bank5 (0x2000u + poff + (unsigned) col);
			for (int bit = 0; bit < 8; bit++)
			{
				s_UlaSrc[col * 16 + bit] = (b0 << bit) & 0x80 ? ink : paper;
				s_UlaSrc[col * 16 + 8 + bit] = (b1 << bit) & 0x80 ? ink : paper;
			}
		}
	}
	else
	{
		const unsigned pbase = (hicolour ? ((mode & 1) ? 0x2000u : 0u) : (mode == 1 ? 0x2000u : 0u)) + poff;
		const unsigned abase = hicolour ? 0x2000u + poff : (mode == 1 ? 0x3800u : 0x1800u) + (unsigned) (ey / 8) * 32;
		for (int col = 0; col < 32; col++)
		{
			const unsigned pa = pbase + (unsigned) col, aa = abase + (unsigned) col;
			const uint8_t pixels = b7 ? Bank7 (pa) : Bank5 (pa);
			const uint8_t attr = b7 ? Bank7 (aa) : Bank5 (aa);
			uint32_t ink, paper;
			UlaInkPaper (&c, attr, false, &ink, &paper);
			uint32_t *d = s_UlaSrc + col * 8;
			for (int bit = 0; bit < 8; bit++)
			{
				d[bit] = (pixels << bit) & 0x80 ? ink : paper;
			}
		}
	}

	// scrolled into the row (zxula.vhd:199, ula.cpp's fold_ula_x: display cell C shows the 14 MHz stream's cell
	// C + 2 x NR 0x26 + NR 0x68 bit 2, mod 512; a standard pixel is two cells, a hi-res pixel one)
	const unsigned sx = nx.nr[0x26];
	if (w == 320)
	{
		for (int x = 0; x < 256; x++) s_Ula[32 + x] = s_UlaSrc[((unsigned) x + sx) & 0xFF];
	}
	else
	{
		const unsigned add = 2 * sx + (fine ? 1u : 0u);
		for (int cell = 0; cell < 512; cell++)
		{
			const unsigned s = ((unsigned) cell + add) & 0x1FF;
			s_Ula[NX_DISP_X + cell] = s_UlaSrc[hires ? s : s >> 1];
		}
	}
	// the clip window, in the 256-pixel display's coordinates (apply_ula_clip)
	const int k = w == 640 ? 2 : 1;
	if (cl.x1 > 0)
	{
		memset (s_Ula + dx, 0, (size_t) ((cl.x1 > 256 ? 256 : cl.x1) * k) * sizeof s_Ula[0]);
	}
	if (cl.x2 < 255)
	{
		memset (s_Ula + dx + (cl.x2 + 1) * k, 0, (size_t) ((255 - cl.x2) * k) * sizeof s_Ula[0]);
	}
	return w;
}

// ---- the compositor (renderer.cpp's composite_scanline_mode)

// One pixel: u, l, s, t the layers (0 transparent), lp Layer 2's priority, tb the tilemap below the ULA, bex the
// border exception's border; prio constant in each caller's loop
static inline __attribute__((always_inline)) uint32_t Pixel (int prio, bool stencil, uint32_t u, uint32_t l,
							   uint32_t s, uint32_t t, bool lpb, bool tb, bool border,
							   uint32_t fallback)
{
	const bool ut = u == 0, lt = l == 0, st = s == 0, tt = t == 0;
	const bool lp = !lt && lpb;
	uint32_t up;
	bool utt;
	if (stencil)
	{
		utt = ut || tt;
		up = utt ? 0 : Rgb333ToArgb (R3 (u) & R3 (t), G3 (u) & G3 (t), B3 (u) & B3 (t));
	}
	else
	{
		utt = ut && tt;
		up = (!tt && (!tb || ut)) ? t : u;
	}
	const bool bex = border && tt && !st;		// the border exception (orders 3 to 5)
	switch (prio)
	{
	case 0:	if (lp) return l; if (!st) return s; if (!lt) return l; if (!utt) return up; return fallback;	// SLU
	case 1:	if (lp || !lt) return l; if (!st) return s; if (!utt) return up; return fallback;		// LSU
	case 2:	if (lp) return l; if (!st) return s; if (!utt) return up; if (!lt) return l; return fallback;	// SUL
	case 3:	if (lp || !lt) return l; if (!utt && !bex) return up; if (!st) return s; return fallback;	// LUS
	case 4:	if (lp) return l; if (!utt && !bex) return up; if (!st) return s; if (!lt) return l; return fallback;	// USL
	case 5:	if (lp) return l; if (!utt && !bex) return up; if (!lt) return l; if (!st) return s; return fallback;	// ULS
	default:							// 6, 7: the blend modes
	{
		uint32_t mx = 0, top = 0, bot = 0;
		bool mxt = true, topt = true, bott = true;
		switch (nx.blend)
		{
		case 0:	mx = u; mxt = ut; top = t; topt = tt || tb; bot = t; bott = tt || !tb;	break;
		case 2:	mx = up; mxt = utt;							break;
		case 3:	mx = t; mxt = tt; top = u; topt = ut || !tb; bot = u; bott = ut || tb;	break;
		default:
			if (tb) { top = u; topt = ut; bot = t; bott = tt; }
			else { top = t; topt = tt; bot = u; bott = ut; }
			break;
		}
		unsigned rs = (lt ? 0 : R3 (l)) + (mxt ? 0 : R3 (mx));
		unsigned gs = (lt ? 0 : G3 (l)) + (mxt ? 0 : G3 (mx));
		unsigned bs = (lt ? 0 : B3 (l)) + (mxt ? 0 : B3 (mx));
		uint32_t mix;
		if (prio == 6)
		{
			mix = Rgb333ToArgb (rs > 7 ? 7 : rs, gs > 7 ? 7 : gs, bs > 7 ? 7 : bs);
		}
		else
		{
			if (!mxt)
			{
				rs = rs <= 4 ? 0 : (((rs >> 2) & 3) == 3 ? 7 : (rs + 0x0B) & 0x0F);
				gs = gs <= 4 ? 0 : (((gs >> 2) & 3) == 3 ? 7 : (gs + 0x0B) & 0x0F);
				bs = bs <= 4 ? 0 : (((bs >> 2) & 3) == 3 ? 7 : (bs + 0x0B) & 0x0F);
			}
			mix = Rgb333ToArgb (rs & 7, gs & 7, bs & 7);
		}
		if (lp) return mix;
		if (!topt) return top;
		if (!st) return s;
		if (!bott) return bot;
		if (!lt) return mix;
		return fallback;
	}
	}
}

// w pixels (320 or 640); the border's span [bl, br) (none when the ULA is off); into out at ow pixels: 640 (320
// doubled), or 320 (640 averaged in pairs)
#define COMPOSE(P, ST)									\
	for (int x = 0; x < w; x++)							\
	{										\
		const uint32_t r = Pixel ((P), (ST), u[x], l[x], s[x], t[x], lpr[x], tbl[x],	\
					  border_row || x < bl || x >= br, fallback);	\
		if (w == ow) out[x] = r;						\
		else if (w == 320) { out[2 * x] = out[2 * x + 1] = r; }			\
		else if (x & 1) out[x >> 1] = 0xFF000000u | ((((out[x >> 1] & 0xFEFEFEu) + (r & 0xFEFEFEu)) >> 1)); \
		else out[x >> 1] = r;							\
	}

static void Compose (uint32_t *out, int ow, int w, const uint32_t *u, const uint32_t *l, const uint32_t *s,
		     const uint32_t *t, const uint8_t *lpr, const uint8_t *tbl, bool border_row, int bl, int br,
		     bool stencil, uint32_t fallback)
{
	if (stencil)
	{
		COMPOSE (nx.prio, true);
		return;
	}
	switch (nx.prio)
	{
	case 0:	COMPOSE (0, false);	break;
	case 1:	COMPOSE (1, false);	break;
	case 2:	COMPOSE (2, false);	break;
	case 3:	COMPOSE (3, false);	break;
	case 4:	COMPOSE (4, false);	break;
	case 5:	COMPOSE (5, false);	break;
	case 6:	COMPOSE (6, false);	break;
	default: COMPOSE (7, false);	break;
	}
}

// RaspMetal (Next Point on the 3B+: Compose 3.1 ms a frame): the ULA off, no stencil, priorities 0 to 5, out
// as wide as the row: Pixel with the ULA's layer 0, no border and the tilemap's below-the-ULA bit clear (with the ULA
// transparent it changes nothing outside the blends), constants the compiler folds; a row without sprites without them
// too. The same pixels as Compose
#define COMPOSE_NOU(P, SPR)								\
	for (int x = 0; x < w; x++)							\
	{										\
		out[x] = Pixel ((P), false, 0u, l[x], (SPR) ? s[x] : 0u, t[x], lpr[x], false, false, fallback);	\
	}

static void ComposeNoUla (uint32_t *out, int w, const uint32_t *l, const uint32_t *s, bool spr, const uint32_t *t,
			  const uint8_t *lpr, uint32_t fallback)
{
	switch (nx.prio * 2 + (spr ? 1 : 0))
	{
	case 0:	COMPOSE_NOU (0, false);	break;
	case 1:	COMPOSE_NOU (0, true);	break;
	case 2:	COMPOSE_NOU (1, false);	break;
	case 3:	COMPOSE_NOU (1, true);	break;
	case 4:	COMPOSE_NOU (2, false);	break;
	case 5:	COMPOSE_NOU (2, true);	break;
	case 6:	COMPOSE_NOU (3, false);	break;
	case 7:	COMPOSE_NOU (3, true);	break;
	case 8:	COMPOSE_NOU (4, false);	break;
	case 9:	COMPOSE_NOU (4, true);	break;
	case 10: COMPOSE_NOU (5, false); break;
	default: COMPOSE_NOU (5, true);	break;
	}
}

// RaspMetal: ComposeNoUla's pixels with Layer 2 and the sprites 320 wide and the tilemap 640: output pixels
// 2x and 2x + 1 from the same Layer 2 and sprite pixel x, composed once where the tilemap's two are the same
#define COMPOSE_PAIRS(P, SPR)								\
	for (int x = 0; x < 320; x++)							\
	{										\
		const uint32_t t0 = t[2 * x], t1 = t[2 * x + 1], lx = l[x], sx = (SPR) ? s[x] : 0u;	\
		const uint8_t px = lpr[x];							\
		const uint32_t r0 = Pixel ((P), false, 0u, lx, sx, t0, px, false, false, fallback);	\
		out[2 * x] = r0;								\
		out[2 * x + 1] = t1 == t0 ? r0 : Pixel ((P), false, 0u, lx, sx, t1, px, false, false, fallback);	\
	}

static void ComposePairs (uint32_t *out, const uint32_t *l, const uint32_t *s, bool spr, const uint32_t *t,
			  const uint8_t *lpr, uint32_t fallback)
{
	switch (nx.prio * 2 + (spr ? 1 : 0))
	{
	case 0:	COMPOSE_PAIRS (0, false);	break;
	case 1:	COMPOSE_PAIRS (0, true);	break;
	case 2:	COMPOSE_PAIRS (1, false);	break;
	case 3:	COMPOSE_PAIRS (1, true);	break;
	case 4:	COMPOSE_PAIRS (2, false);	break;
	case 5:	COMPOSE_PAIRS (2, true);	break;
	case 6:	COMPOSE_PAIRS (3, false);	break;
	case 7:	COMPOSE_PAIRS (3, true);	break;
	case 8:	COMPOSE_PAIRS (4, false);	break;
	case 9:	COMPOSE_PAIRS (4, true);	break;
	case 10: COMPOSE_PAIRS (5, false); break;
	default: COMPOSE_PAIRS (5, true);	break;
	}
}

static const uint32_t *Widen (int k, const uint32_t *src)	// a 320-wide layer doubled
{
	for (int x = 0; x < 320; x++)
	{
		s_Wide[k][2 * x] = s_Wide[k][2 * x + 1] = src[x];
	}
	return s_Wide[k];
}

static const uint8_t *Widen8 (int k, const uint8_t *src)
{
	for (int x = 0; x < 320; x++)
	{
		s_Wide8[k][2 * x] = s_Wide8[k][2 * x + 1] = src[x];
	}
	return s_Wide8[k];
}

void nx_render_row_w (uint32_t *out, int out_width, int row, unsigned layers)
{
	s_T14 = Rgb8ToArgb (nx.transp_rgb) & RGB8_MASK;
	const bool ula = nx.ula_on && (layers & NX_LAYER_ULA);
	const int uw = ula ? UlaRow (row) : 0;
	L2AsFetched (row);
	const int lw = (layers & NX_LAYER_L2) ? Layer2Row (row) : 0;
	L2AsWritten ();
	const int tw = (layers & NX_LAYER_TM) ? TilemapRow (row) : 0;
	const int sw = SpritesRow (row) && (layers & NX_LAYER_SPR) ? 320 : 0;

	if (s_One8[0] == 0)
	{
		memset (s_One8, 1, sizeof s_One8);
	}
	const int w = lw == 640 || tw == 640 || uw == 640 ? 640 : 320;
	// RaspMetal: the 80-column tilemap the only 640-wide layer, the ULA off: Layer 2
	// and the sprites stay 320 wide and a pair of output pixels is composed once where the tilemap's two are the same,
	// instead of both widened and 640 composed (Next Point on the 3B+: about 1 ms a frame less). The same pixels
	if (!ula && nx.prio < 6 && out_width == 640 && tw == 640 && lw != 640)
	{
		ComposePairs (out, lw ? s_L2 : s_Zero, sw ? s_Spr : s_Zero, sw != 0, s_Tm, lw ? s_L2Prio : s_Zero8,
			      FallbackArgb (nx.fallback));
		return;
	}
	const uint32_t *u = ula ? s_Ula : s_Zero, *l = lw ? s_L2 : s_Zero, *s = sw ? s_Spr : s_Zero;
	const uint32_t *t = tw ? s_Tm : s_Zero;
	const uint8_t *lpr = lw ? s_L2Prio : s_Zero8;
	// the tilemap's below-the-ULA where it has no pixel: 0 while it is on, !NR 0x6B bit 0 while off
	const uint8_t *tbl = tw ? s_TmBelow : (nx.tm_on ? s_Zero8 : (nx.tm_over_ula ? s_Zero8 : s_One8));
	if (w == 640)
	{
		if (uw == 320) u = Widen (0, u);
		if (lw == 320) { l = Widen (1, l); lpr = Widen8 (0, lpr); }
		if (sw) s = Widen (2, s);
		if (tw == 320) { t = Widen (3, t); tbl = Widen8 (1, tbl); }
	}
	const int y = row - NX_DISP_Y;
	const bool border_row = ula && (y < 0 || y >= 192);
	const int bl = ula ? (w == 640 ? NX_DISP_X : 32) : 0, br = ula ? (w == 640 ? NX_DISP_X + 512 : 288) : w;
	const bool stencil = nx.stencil && nx.tm_on && (layers & NX_LAYER_TM) && ula;
	if (!ula && nx.prio < 6 && w == out_width)	// RaspMetal: the common case without the ULA's logic
	{
		ComposeNoUla (out, w, l, s, sw != 0, t, lpr, FallbackArgb (nx.fallback));
	}
	else if (!ula && nx.prio < 6 && w == 320 && out_width == 640)	// RaspMetal: the
	{							// same at 320, each pixel then doubled (Atic Atac on the
		static uint32_t s_Half[320];			// 3B+: 3.1-3.3 µs a row against the general 4.5)
		ComposeNoUla (s_Half, 320, l, s, sw != 0, t, lpr, FallbackArgb (nx.fallback));
		for (int x = 0; x < 320; x++)
		{
			out[2 * x] = out[2 * x + 1] = s_Half[x];
		}
	}
	else
	{
		Compose (out, out_width, w, u, l, s, t, lpr, tbl, border_row, bl, br, stencil, FallbackArgb (nx.fallback));
	}
}

void nx_render_row (uint32_t *out, int row, unsigned layers)
{
	nx_render_row_w (out, NX_FB_W, row, layers);
}

// RaspMetal: a border pixel with no other layer, as the compositor gives it (Pixel, every priority but the blend
// modes): the ULA's border colour, or the fallback where the ULA is off or its border is transparent
uint32_t nx_border_argb (void)
{
	s_T14 = Rgb8ToArgb (nx.transp_rgb) & RGB8_MASK;		// as nx_render_row_w sets it (the line may precede the rows)
	const uint32_t fallback = FallbackArgb (nx.fallback);
	if (!nx.ula_on) return fallback;
	const nx_ula_colours_t c = UlaColours ();
	const int mode = nx.ula_bank7 ? 0 : nx.port_ff & 7;
	const uint32_t b = UlaBorder (&c, mode >= 6);
	return b != 0 ? b : fallback;
}
