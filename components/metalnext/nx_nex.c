// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// A port of jnext's code (https://github.com/jorgegv/jnext, GPL-3.0-or-later), so under jnext's licence (
//LICENSES.md); the parts it follows are named below.
//
// MetalNext's NEX loader: a NEX program loaded onto the running machine as
// NextZXOS's .nexload does, on a NextZXOS-resident state (quick mode's base: the warm start recorded by
// our own boot, nx_warm.c), the 48K ROM paged first as NextZXOS hands over to the program (jnext's
// init_for_load_from_file). The rules, step by step, are jnext's (5e92871): core/nex_loader.cpp's NexLoader::load
// and ::apply, and core/emulator.cpp's Emulator::load_nex (the BC, the entry address on the stack, the handle),
// which cite nexload.asm and nexload2.asm. Written anew in C onto the core's NextREG, port and memory functions.
// A file kept open for the program (file_handle): the handle given as nexload gives it, and nx_nex_handle tells the
// caller where its bank loading left the file, for the esxDOS stand-in's handle 2 (nx_esxdos_nex). Not yet: the
// command line (V1.3's buffer stays empty). Since followed from jnext 1.5: the classic Layer 2 loading screen in
// banks 9-11 (GH #573).
#include "nx.h"

#include <stdio.h>
#include <string.h>

#define L2_BIG_SIZE		81920
#define COPPER_BLOCK_SIZE	2048
#define HANDLE			2		// jnext's ExtendedNexHost::kHandle

static bool s_KeepOpen;			// the last NEX loaded asked for its file kept open
static uint32_t s_Payload;		// where nexload's bank loading left that file: after the last bank

enum { SCR_LAYER2 = 0x01, SCR_ULA = 0x02, SCR_LORES = 0x04, SCR_HIRES = 0x08, SCR_HICOLOUR = 0x10,
       SCR_EXT2 = 0x40, SCR_NO_PAL = 0x80, SCR_KNOWN = 0xDF };
enum { SCR2_NONE, SCR2_L2_320x256, SCR2_L2_640x256, SCR2_TILEMODE };

typedef struct
{
	char version[4];
	uint8_t ram_required, num_banks, screen_flags, border, banks[112];
	uint16_t sp, pc, file_handle, cli_addr, cli_size;
	uint8_t loading_bar, bar_colour, loading_delay, start_delay, preserve_regs, hires_colour, entry_bank;
	uint8_t expansion_bus, screen_flags2, copper_flag, tilemode[4];
	uint32_t banks_offset;
} nx_nex_header_t;

static const uint8_t BankOrder[112] = {		// nexload's: banks 5, 2, 0, 1, 3, 4, 6, 7, then 8 to 111
	5, 2, 0, 1, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29,
	30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57,
	58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85,
	86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110,
	111};

static uint16_t U16 (const uint8_t *p)	{ return (uint16_t) (p[0] | (p[1] << 8)); }
static uint32_t U32 (const uint8_t *p)	{ return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24); }

static void NR (uint8_t reg, uint8_t value)	{ nx_nextreg_write (reg, value); }

// len bytes from src into the MMU's pages from page (8 KB each), at offset into the first, as jnext's
// write_to_ram (through a slot: the BRAMs where the MMU maps them)
static void ToPages (unsigned page, size_t offset, const uint8_t *src, size_t len)
{
	while (len > 0)
	{
		const size_t chunk = len < 0x2000 - offset ? len : 0x2000 - offset;
		memcpy (nx_page_ptr ((uint8_t) page) + offset, src, chunk);
		src += chunk;
		len -= chunk;
		page++;
		offset = 0;
	}
}

static void FillPages (unsigned page, size_t offset, size_t len, uint8_t value)
{
	static uint8_t fill[0x1800];
	memset (fill, value, len < sizeof fill ? len : sizeof fill);
	ToPages (page, offset, fill, len);
}

static void SplitScreen (const uint8_t *src)		// LoRes, HiRes, HiColour: two halves at 0x4000, 0x6000
{
	ToPages (10, 0, src, 6144);
	ToPages (11, 0, src + 6144, 6144);
}

// nex_loader.h's nex_loading_screen_display: port 0x123B, NR 0x15, Timex's port 0xFF
static void ScreenDisplay (uint8_t port_123b, uint8_t nr15, uint8_t port_ff)
{
	nx_out (0x123B, port_123b, nx.mc);
	NR (0x15, nr15);
	nx_out ((uint16_t) ((port_ff << 8) | 0xFF), port_ff, nx.mc);
}

static bool PaletteBlock (uint8_t sf, bool v13)
{
	if (sf & SCR_NO_PAL) return false;
	if (!v13 && (sf & (SCR_ULA | SCR_HIRES | SCR_HICOLOUR))) return false;
	return (sf & (SCR_LAYER2 | SCR_LORES | SCR_EXT2)) != 0;
}

static uint8_t ClassicBlocks (uint8_t sf, uint8_t sf2, bool v13)
{
	const uint8_t classic = SCR_LAYER2 | SCR_ULA | SCR_LORES | SCR_HIRES | SCR_HICOLOUR;
	return (v13 && sf2 != SCR2_NONE) ? (uint8_t) (sf & ~classic) : sf;
}

static void RenderProgressMark (uint8_t d, uint8_t colour)	// the loading bar (nex_loader.h)
{
	uint8_t *lo = nx_page_ptr (22), *hi = nx_page_ptr (23);	// bank 11, at slots 6 and 7 (0xC000, 0xE000)
	const uint8_t l = (uint8_t) (d * 2 + 18);
	hi[0x1E00 + l] = colour;
	hi[0x1F00 + l] = colour;
	hi[0x1F00 + (uint8_t) (l + 1)] = colour;
	hi[0x1E00 + (uint8_t) (l + 1)] = colour;
	(void) lo;
}

// The header at raw read into h, and what it lays out: V1.3, the screen flags and classic blocks, the banks' offset (the
// blocks before them) and the banks declared; 0, or nx_nex_load's error (why says it). RaspMetal: taken out of
// nx_nex_load for nx_nex_need
static int Layout (const uint8_t *raw, bool allow_v13, nx_nex_header_t *h, bool *v13p, uint8_t *sfp, uint8_t *blkp,
		   size_t *bank_offsetp, unsigned *declaredp, char *why, size_t why_len)
{
	memcpy (h->version, raw + 4, 4);
	h->ram_required = raw[8]; h->num_banks = raw[9]; h->screen_flags = raw[10]; h->border = raw[11];
	h->sp = U16 (raw + 12); h->pc = U16 (raw + 14);
	memcpy (h->banks, raw + 18, 112);
	h->loading_bar = raw[130]; h->bar_colour = raw[131]; h->loading_delay = raw[132]; h->start_delay = raw[133];
	h->preserve_regs = raw[134]; h->hires_colour = raw[138]; h->entry_bank = raw[139];
	h->file_handle = U16 (raw + 140); h->expansion_bus = raw[142];
	h->banks_offset = U32 (raw + 144); h->cli_addr = U16 (raw + 148); h->cli_size = U16 (raw + 150);
	h->screen_flags2 = raw[152]; h->copper_flag = raw[153]; memcpy (h->tilemode, raw + 154, 4);
	const uint8_t version = (uint8_t) ((((h->version[1] - '0') & 0x0F) << 4) | (h->version[3] & 0x0F));
	const bool v13 = *v13p = memcmp (h->version, "V1.3", 4) == 0;
	if (version > 0x13 || (version > 0x12 && !allow_v13))
	{
		snprintf (why, why_len, "version %.4s (V1.3 is experimental, as jnext's)", h->version);
		return -2;
	}

	// the blocks before the banks (nex_screen_bytes), the banks' offset, the size
	const uint8_t sf = *sfp = h->screen_flags;
	if (sf & ~SCR_KNOWN)
	{
		snprintf (why, why_len, "unknown screen flags %02x", sf);
		return -3;
	}
	size_t screen_bytes = PaletteBlock (sf, v13) ? 512 : 0;
	const uint8_t blk = *blkp = ClassicBlocks (sf, h->screen_flags2, v13);
	if (blk & SCR_LAYER2)	screen_bytes += 49152;
	if (blk & SCR_ULA)	screen_bytes += 6912;
	if (blk & SCR_LORES)	screen_bytes += 12288;
	if (blk & SCR_HIRES)	screen_bytes += 12288;
	if (blk & SCR_HICOLOUR)	screen_bytes += 12288;
	if (v13 && (sf & SCR_EXT2) && (h->screen_flags2 == SCR2_L2_320x256 || h->screen_flags2 == SCR2_L2_640x256))
	{
		screen_bytes += L2_BIG_SIZE;
	}
	const size_t copper_bytes = v13 && h->copper_flag ? COPPER_BLOCK_SIZE : 0;
	size_t bank_offset = 512 + screen_bytes + copper_bytes;		// *bank_offsetp below
	if (v13 && h->banks_offset != 0 && h->banks_offset != bank_offset)
	{
		if (h->banks_offset < bank_offset)
		{
			snprintf (why, why_len, "banks_offset %u inside the header's blocks", (unsigned) h->banks_offset);
			return -4;
		}
		bank_offset = h->banks_offset;
	}
	unsigned declared = 0;
	for (int b = 0; b < 112; b++) declared += h->banks[b] != 0;
	*bank_offsetp = bank_offset;
	*declaredp = declared;
	return 0;
}

// RaspMetal: the bytes nx_nex_load needs of a NEX from its 512-byte header: the blocks
// before the banks and the banks it declares (the rest, a program's own data, can stay on the card); 0 if the header isn't
// one nx_nex_load takes (it then says why)
size_t nx_nex_need (const uint8_t header[512], bool allow_v13)
{
	nx_nex_header_t h;
	bool v13;
	uint8_t sf, blk;
	size_t bank_offset;
	unsigned declared;
	char why[8];
	if (Layout (header, allow_v13, &h, &v13, &sf, &blk, &bank_offset, &declared, why, sizeof why) != 0) return 0;
	return bank_offset + (size_t) declared * 16384;
}

int nx_nex_load (const uint8_t *file, size_t size, bool allow_v13, char *why, size_t why_len)
{
	nx_nex_header_t h;
	if (size < 512)
	{
		snprintf (why, why_len, "too small (%u bytes)", (unsigned) size);
		return -1;
	}
	bool v13;
	uint8_t sf, blk;
	size_t bank_offset;
	unsigned declared;
	const int layout = Layout (file, allow_v13, &h, &v13, &sf, &blk, &bank_offset, &declared, why, why_len);
	if (layout != 0) return layout;
	if (size < bank_offset + (size_t) declared * 16384)
	{
		snprintf (why, why_len, "truncated (%u bytes, the header %u)", (unsigned) size,
			  (unsigned) (bank_offset + declared * 16384));
		return -5;
	}

	// apply: first the handover NextZXOS makes as a dot command ends (its rst $20), with the 48K BASIC ROM paged; the
	// base was recorded with NextZXOS's PAUSE running in ROM 0 (jnext's init_for_load_from_file, measured there on
	// the real .nexload chain: 7FFD 0x10, 1FFD 0x06 at the program's first instruction)
	nx_rom3_handover ();
	const bool reset = h.preserve_regs == 0, prologue = !v13;
	if (prologue || reset)
	{
		NR (0x52, 10); NR (0x53, 11); NR (0x54, 4); NR (0x55, 5);
	}
	if (reset)
	{
		NR (0x50, 0xFF); NR (0x51, 0xFF);
		NR (0x62, 0x00); NR (0x61, 0x00);
		const uint8_t nr06 = nx_nextreg_read (0x06), nr08 = nx_nextreg_read (0x08);
		if (v13)
		{
			NR (0x06, (uint8_t) ((nr06 | 0x09) & 0xAD));
			NR (0x08, (uint8_t) ((nr08 | 0xDE) & 0xFE));
		}
		else
		{
			NR (0x06, (uint8_t) ((nr06 & ~0x10) | 0x08));
			NR (0x08, (uint8_t) ((nr08 & 0x10) | 0xCE));
		}
	}
	NR (0x07, reset || v13 ? 0x03 : 0x02);
	if (reset || prologue)
	{
		NR (0x42, 0x0F);
		NR (0x15, 0x01);
	}
	if (reset)
	{
		NR (0x14, 0xE3); NR (0x4A, 0x00); NR (0x4B, 0xE3); NR (0x12, 0x09); NR (0x13, 0x0C); NR (0x1C, 0x0F);
		NR (0x18, 0x00); NR (0x18, 0xFF); NR (0x18, 0x00); NR (0x18, 0xBF);
		NR (0x19, 0x00); NR (0x19, 0xFF); NR (0x19, 0x00); NR (0x19, 0xBF);
		NR (0x1A, 0x00); NR (0x1A, 0xFF); NR (0x1A, 0x00); NR (0x1A, 0xBF);
		NR (0x1B, 0x00); NR (0x1B, 0x9F); NR (0x1B, 0x00); NR (0x1B, 0xFF);
		NR (0x16, 0x00); NR (0x17, 0x00);
	}
	if (reset || prologue)
	{
		NR (0x43, 0x00);
	}
	if (prologue)
	{
		NR (0x40, 0x18); NR (0x41, 0xE3);
	}
	if (reset)
	{
		NR (0x40, 0x00);
		if (prologue) NR (0x43, 0x20);
		else { NR (0x6E, 0x00); NR (0x6F, 0x00); }
	}
	const uint8_t sf2 = v13 && (sf & SCR_EXT2) ? h.screen_flags2 : SCR2_NONE;
	if (!v13)
	{
		nx_out (0x00FE, 0x00, nx.mc);
		FillPages (10, 0x1800, 0x0300, 0x00);
	}
	else if (reset)
	{
		nx_out (0x00FE, h.border, nx.mc);
		FillPages (10, 0x0000, 0x1800, 0x00);
		FillPages (10, 0x1800, 0x0300, (uint8_t) (h.border << 3));
	}
	if (v13 && reset)					// the ULA's classic colours into the tilemap's palette
	{
		static const uint8_t Classic[16] = {0x00, 0x02, 0xA0, 0xA2, 0x14, 0x16, 0xB4, 0xB6,
						    0x00, 0x03, 0xE0, 0xE7, 0x1C, 0x1F, 0xFC, 0xFF};
		NR (0x43, 0x30); NR (0x40, 0x00);
		for (int rep = 0; rep < 16; rep++) for (int i = 0; i < 16; i++) NR (0x41, Classic[i]);
		NR (0x43, 0x00);
	}
	size_t offset = 512;
	if (PaletteBlock (sf, v13))
	{
		uint8_t ctrl;
		if (v13)
		{
			ctrl = h.screen_flags2 == SCR2_TILEMODE ? 0x30
			       : (h.screen_flags2 != SCR2_NONE || (sf & SCR_LAYER2)) ? 0x10 : 0x00;
		}
		else
		{
			ctrl = (sf & SCR_LORES) ? 0x01 : 0x10;
		}
		NR (0x43, ctrl);
		NR (0x40, 0x00);
		for (int i = 0; i < 256; i++)
		{
			NR (0x44, file[offset + 2 * i]);
			NR (0x44, file[offset + 2 * i + 1] & 0x01);
		}
		offset += 512;
	}
	if (blk & SCR_LAYER2)
	{
		// banks 9-11 (page 18), the banks NR 0x12 = 9 shows: nexload.asm's LAYER_2_PAGE_0/1/2 = 9/10/11, nexload2.asm's
		// LAYER2_BANK * 2 (jnext 1.5's GH #573; 1.4.1 and we had page 16, which showed the screen 64 rows up)
		ToPages (18, 0, file + offset, 49152);
		offset += 49152;
		ScreenDisplay (0x02, 0x01, 0x00);
	}
	if (blk & SCR_ULA)
	{
		ToPages (10, 0, file + offset, 6912);
		offset += 6912;
		ScreenDisplay (0x00, 0x01, 0x00);
	}
	if (blk & SCR_LORES)
	{
		SplitScreen (file + offset);
		offset += 12288;
		ScreenDisplay (0x00, 0x81, 0x03);
	}
	if (blk & SCR_HIRES)
	{
		SplitScreen (file + offset);
		offset += 12288;
		ScreenDisplay (0x00, 0x01, (uint8_t) ((h.hires_colour & 0x38) | 0x06));
	}
	if (blk & SCR_HICOLOUR)
	{
		SplitScreen (file + offset);
		offset += 12288;
		ScreenDisplay (0x00, 0x01, 0x02);
	}
	if (sf2 == SCR2_L2_320x256 || sf2 == SCR2_L2_640x256)
	{
		const bool is320 = sf2 == SCR2_L2_320x256;
		ToPages (18, 0, file + offset, L2_BIG_SIZE);
		offset += L2_BIG_SIZE;
		NR (0x1C, 0x01); NR (0x18, 0x00); NR (0x18, 0x9F); NR (0x18, 0x00); NR (0x18, 0xFF);
		NR (0x70, (uint8_t) ((h.hires_colour & 0x0F) | (is320 ? 0x10 : 0x20)));
		NR (0x12, 9);
		NR (0x69, 0x80);
	}
	else if (sf2 == SCR2_TILEMODE)
	{
		NR (0x6B, h.tilemode[0]); NR (0x6C, h.tilemode[1]); NR (0x6E, h.tilemode[2]); NR (0x6F, h.tilemode[3]);
		NR (0x69, 0x00);
	}
	if (v13 && h.copper_flag)
	{
		for (size_t i = 0; i < COPPER_BLOCK_SIZE; i++) NR (0x63, file[offset + i]);
		NR (0x62, 0x40);
		offset += COPPER_BLOCK_SIZE;
	}
	if (h.expansion_bus == 0)
	{
		NR (0x80, (uint8_t) (nx_nextreg_read (0x80) & 0x0F));
	}

	// the banks, in nexload's order, each a step of the loading bar (V1.0-1.2)
	s_KeepOpen = false;
	offset = bank_offset;
	const bool bar = h.loading_bar && !v13;
	unsigned loaded = 0;
	for (int d = 0; d < 112; d++)
	{
		const unsigned bank = BankOrder[d];
		if (h.banks[bank])
		{
			ToPages (bank * 2, 0, file + offset, 16384);
			offset += 16384;
			loaded++;
		}
		if (bar)
		{
			RenderProgressMark ((uint8_t) d, h.bar_colour);
		}
	}
	s_Payload = (uint32_t) offset;				// jnext's payload_offset: a bare F_READ gets what follows
	s_KeepOpen = h.file_handle != 0;
	const uint32_t hold = v13 ? loaded * h.loading_delay + h.start_delay
				  : (sf != 0 ? 109u * h.loading_delay : 0u) + h.start_delay;
	if (hold > 0 && h.pc != 0)
	{
		nx.hold_frames = hold;
	}

	// the entry registers (nexload's)
	uint16_t r[12];
	uint8_t halted, i_reg, r_reg;
	nx_get_cpu_regs (r, &halted);
	nx_get_cpu_ir (&i_reg, &r_reg);
	if (h.pc != 0)
	{
		r[11] = h.pc;			// PC
		r[3] = h.pc;			// HL
		r[10] = h.sp;			// SP
		r[0] = 0x0044;			// AF
		r[9] = 0x5C3A;			// IY
		r[4] = 0x0149; r[5] = 0x0B00; r[6] = 0x369B; r[7] = 0x339B;	// AF' BC' DE' HL'
		if (v13)
		{
			r[2] = h.cli_addr != 0 && h.cli_size != 0 ? (uint16_t) (h.cli_addr + h.cli_size) : h.cli_addr;
			bool any = false;
			for (int b = 0; b < 112; b++) any = any || h.banks[b];
			r[8] = h.file_handle == 0 ? 0x0000 : any ? 0xC000 : 0x0001;
		}
		else
		{
			const uint8_t e = h.start_delay != 0 ? 0x00 : h.loading_bar ? h.bar_colour : 0xA3;
			r[2] = (uint16_t) (0x6F00 | e);
			uint16_t ix = 0xC000;
			if (sf != 0)
			{
				if ((sf & 0x80) == 0 && (sf & 0x1A) == 0) ix = 0xC200;
				if (sf & 0x01) ix = 0xC000;
				if (sf & 0x02) ix = 0x4000;
				if (sf & 0x1C) ix = 0x6000;
			}
			for (int d = 0; d < 112; d++)
			{
				const int bank = BankOrder[d];
				if (h.banks[bank]) ix = bank == 5 ? 0x4000 : bank == 2 ? 0x8000 : 0xC000;
			}
			r[8] = ix;
		}
		i_reg = 0x09;
		r_reg = NX_NEX_START_R;		// jnext's (its warm start's: a program's LD A,R seed, SpecBong's)
		halted = 0;
	}
	const bool v13_block = (blk & 0x1F) != 0 || sf2 != SCR2_NONE;
	if (v13 ? v13_block : sf != 0)
	{
		nx_out (0x00FE, h.border, nx.mc);
	}
	const uint8_t pre6 = nx.slot_page[6], pre7 = nx.slot_page[7];
	NR (0x56, (uint8_t) (h.entry_bank * 2));
	NR (0x57, (uint8_t) (h.entry_bank * 2 + 1));
	if (v13 && h.cli_addr != 0 && h.cli_size != 0)	// no arguments: an empty line
	{
		nx.wr[h.cli_addr >> 13][h.cli_addr & 0x1FFF] = 0;
	}
	if (h.pc == 0)						// load only: the CPU parked
	{
		NR (0x56, pre6);
		NR (0x57, pre7);
		nx.cpu_parked = true;
	}

	// Emulator::load_nex: the handle (in BC, or at its address), else BC 0 (V1.3 0x00FF); the entry address on
	// the stack
	if (h.file_handle != 0)
	{
		if (h.file_handle < 0x4000) r[1] = HANDLE;
		else nx.wr[h.file_handle >> 13][h.file_handle & 0x1FFF] = HANDLE;
	}
	if (h.file_handle == 0 || h.file_handle >= 0x4000)
	{
		r[1] = v13 ? 0x00FF : 0x0000;
	}
	if (h.pc != 0)
	{
		const uint16_t a = (uint16_t) (h.sp - 2), b = (uint16_t) (h.sp - 1);
		nx.wr[a >> 13][a & 0x1FFF] = (uint8_t) h.pc;
		nx.wr[b >> 13][b & 0x1FFF] = (uint8_t) (h.pc >> 8);
		nx_set_cpu_regs (r, i_reg, r_reg, 1, 0, 0, false);	// IM 1, interrupts off
	}
	// jnext's start: its warm start leaves the clock 16 master cycles into the frame (its audio log's load marker,
	// hc 4), where the program's first instruction runs at the speed the machine had; the loader's NR 0x07 is
	// committed after it, on the bus's next idle (a start delay's hold idles it at once: RunCpuTo). Raster reads,
	// interrupts and border writes at 28 MHz as jnext's
	if (h.pc != 0)
	{
		nx.mc = NX_NEX_START_MC;
		if (nx.div_next != 0 && nx.div_next != nx.div) nx.div_defer = true;
	}
	nx.flash_count = NX_NEX_START_FLASH;	// FLASH's phase as jnext's NEX starts (the base's own is arbitrary,
	nx.flash = false;			// as a real Next's since power-on): its toggles on jnext's frames
	why[0] = '\0';
	return 0;
}

bool nx_nex_handle (uint32_t *payload)
{
	*payload = s_Payload;
	return s_KeepOpen;
}
