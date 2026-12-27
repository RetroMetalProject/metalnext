// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// Follows jnext's code in part (https://github.com/jorgegv/jnext at 5e92871, GPL-3.0-or-later), so the whole file is
// under jnext's licence. The parts that follow jnext: the copper
// (copper.cpp), the DMA's reads and bursts (dma.cpp), the interrupt controller's SreqEdge (im2.cpp), the AY register
// reads. The NextREGs, ports, paging, UARTs, NMI, reset, timing and frame loop are RaspMetal's own.
//
// MetalNext's running machine: the CPU (z80emu, P0's, with the Z80N's instructions and 16-bit ports),
// the memory map, the NextREGs and ports into the video state, the copper, DMA, the frame and line interrupts, on
// one timeline of 28 MHz master cycles; each framebuffer row drawn at its raw line's end, as jnext's rows take the
// writes of the raw line they execute in. The rules are jnext's (5e92871): core/emulator.cpp (the NextREG and port
// handlers, the copper's stepping), video/timing.cpp (the machines' timing), peripheral/copper.cpp, dma.cpp,
// video/palette.cpp, sprites.cpp; the boot: memory/mmu.h's arbiter (the boot ROM, configuration mode),
// port/nextreg.cpp's reset, emulator.cpp's NR 0x02 and 0x03 handlers and init.
#include "nx.h"
#include "z80emu/z80emu.h"

int nx_esxdos_trap (struct Z80_STATE *st, int *pc);	// nx_esxdos.c (z80user.h declares it for z80emu)
int Z80EmulateLatch (Z80_STATE *state, int number_cycles, void *context);	// z80emu's latch build (nx_z80latch.c):
int Z80InterruptLatch (Z80_STATE *state, int data_on_bus, void *context);	// run while a slot floats (nx.floating)
int Z80NonMaskableInterruptLatch (Z80_STATE *state, void *context);

#include <string.h>
#ifdef NX_TRACE_BOOT
#include <stdio.h>
#endif

unsigned nx_mc_base;
uint32_t nx_nr_mc = ~0u;
unsigned nx_z80n_unknown;
int nx_cpu_break;
int nx_ei_stop;					// z80user.h: an EI ends the run (a request asserted, interrupts off)

static Z80_STATE s_Cpu;
static bool s_FrameReq, s_LineReq;	// this frame's ULA and line requests raised (the IM2 controller, the status)
static uint8_t s_Vector = 0xFF;		// the byte on the bus at the interrupt's acknowledge
static uint32_t s_LineMc;		// where this frame's line interrupt falls (LineIntMc), kept as its NextREGs change
static uint8_t s_ResetPending;		// NR 0x02's: 1 soft (after the instruction), 2 hard (at the frame's end)
static bool s_EiGrace;			// z80emu's run ended at EI: no interrupt before the next instruction (the DMA's
					// slots may come first, as jnext's)
static void Reset (bool hard);
static void RequestsTo (uint32_t mc);
static void UartTo (uint32_t mc);
static uint8_t UartRead (unsigned reg, uint32_t mc);
static void UartWrite (unsigned reg, uint8_t v, uint32_t mc);
static uint32_t LineIntMc (void);
static uint32_t UlaTe (void);
static bool KeysLive (void);
static int CpuIm (void);
static void TimingInit (void);

#define INT_T		32		// a line interrupt set behind the raster still fires within 32 CPU T-states

// ---- the memory map

#define DM_ROM		(0x08 * 8192)	// DivMMC's ROM and RAM in SRAM (jnext's divmmc: ROM at page 8, RAM from page 16)
#define DM_RAM		(0x10 * 8192)
#define MF_ROM		(0x0A * 8192)	// the Multiface's ROM and RAM in SRAM (jnext's mmu: pages 0x0A, 0x0B)
#define MF_RAM		(0x0B * 8192)

// The ROM's 16 KB in SRAM's first 64 KB by the machine type (mmu.h's current_sram_rom, zxnext.vhd:2981-3008): the
// 48K's one, the +3's four (0x1FFD bit 2, 0x7FFD bit 4), the others' two (0x7FFD bit 4), or as NR 0x8C's locks
// (bits 5, 4) say; whether it is the 48K BASIC ROM (sram_rom3, for DivMMC's automap); and the alternate ROM's
// half (sram_alt_128_n)
#define LK1	(nx.nr[0x8C] & 0x20)
#define LK0	(nx.nr[0x8C] & 0x10)

static unsigned RomBank (void)
{
	switch (nx.mtype)
	{
	case NX_MT_48:		return 0;
	case NX_MT_PLUS3:	return (LK1 || LK0) ? (LK1 ? 2u : 0u) | (LK0 ? 1u : 0u)
						    : ((nx.port_1ffd >> 1) & 2) | ((nx.port_7ffd >> 4) & 1);
	default:		return (LK1 || LK0) ? (LK1 ? 1u : 0u) : (nx.port_7ffd >> 4) & 1;
	}
}

static bool Rom3 (void)
{
	switch (nx.mtype)
	{
	case NX_MT_48:		return true;
	case NX_MT_PLUS3:	return (LK1 || LK0) ? LK1 && LK0 : (nx.port_1ffd & 4) && (nx.port_7ffd & 0x10);
	default:		return (LK1 || LK0) ? LK1 : nx.port_7ffd & 0x10;
	}
}

static bool AltRom128n (void)
{
	if (nx.mtype == NX_MT_48) return !(!LK1 && LK0);
	return (LK1 || LK0) ? LK1 : nx.port_7ffd & 0x10;
}

static uint8_t *PagePtr (uint8_t page, int slot)
{
	if (page == 0xFF)						// the ROM, in SRAM's first 64 KB or apart
	{
		return (nx.rom_in_sram ? nx.ram : nx.rom) + RomBank () * 16384 + (unsigned) (slot & 1) * 8192;
	}
	if (nx.rom_in_sram)
	{
		if (page == 0x0E)
		{
			return nx.bram7;
		}
		if (page == 0x0A || page == 0x0B)
		{
			return nx.bram5 + (page & 1) * 8192;
		}
		if (page >= 0xE0)					// past the SRAM (zxnext.vhd:2964, 3029-3066; jnext's
		{							// mmu.cpp): slots 0 and 1 the ROM, as 0xFF; slots 2-7
			if (slot < 2) return PagePtr (0xFF, slot);		// inactive, the floating bus
			if (nx.open_bus[0] != 0xFF) memset (nx.open_bus, 0xFF, sizeof nx.open_bus);
			return nx.open_bus;
		}
		return nx.ram + (size_t) (page + 0x20) * 8192;
	}
	return nx.ram + (size_t) page * 8192;
}

static bool PageGone (uint8_t page)		// a page whose writes go nowhere: the ROM's, or past the SRAM
{
	return page == 0xFF || (nx.rom_in_sram && page >= 0xE0);
}

void nx_l2_wr_flags (void)			// the slots whose writes reach Layer 2's shown bitmap (its 3 banks at 256 x 192,
{						// 5 at 320 and 640), while it is on: logged for its fetches (nx_video.c)
	const uint8_t *const lo = nx.ram + (size_t) (nx.l2_bank + 16) * 16384u;
	const uint8_t *const hi = lo + (nx.l2_res == 0 ? 3u : 5u) * 16384u;
	for (int s = 0; s < 8; s++)
	{
		nx.l2_wr[s] = nx.l2_on && nx.wr[s] >= lo && nx.wr[s] < hi;
	}
}

static void TmWrFlags (void)			// the slots whose writes reach banks 5 and 7 while the tilemap is on (its map
{						// and definitions): logged for its fetches (nx_video.c)
	const uint8_t *const b5 = nx.rom_in_sram ? nx.bram5 : nx.ram + 10 * 8192, *const b7 = nx.rom_in_sram ? nx.bram7
										  : nx.ram + 14 * 8192;
	for (int s = 0; s < 8; s++)
	{
		const uint8_t *const w = nx.wr[s];
		nx.tm_wr[s] = nx.tm_on && (w == b5 || w == b5 + 8192 || w == b7 || (!nx.rom_in_sram && w == b7 + 8192));
	}
}

static void MapSlots (void)
{
	for (int s = 0; s < 8; s++)
	{
		nx.rd[s] = PagePtr (nx.slot_page[s], s);
		nx.wr[s] = PageGone (nx.slot_page[s]) ? nx.sink : nx.rd[s];
	}
	// the alternate ROM (NR 0x8C bit 7; zxnext.vhd:3021, 3078, 3116-3123): on the ROM's slots outside configuration
	// mode, SRAM's page 0x0C | alt_128_n << 1 | the slot's half, read in place of the ROM, or with bit 6 written
	if ((nx.nr[0x8C] & 0x80) && !nx.config_mode)
	{
		for (int s = 0; s < 2; s++)
		{
			if (nx.slot_page[s] == 0xFF)
			{
				uint8_t *p = nx.ram + (size_t) (0x0C | (AltRom128n () ? 2 : 0) | s) * 8192;
				if (nx.nr[0x8C] & 0x40) nx.wr[s] = p;
				else nx.rd[s] = p;
			}
		}
	}
	// configuration mode (zxnext.vhd:3044-3050): the ROM's slots read and write SRAM's 16 KB bank NR 0x04
	if (nx.config_mode)
	{
		for (int s = 0; s < 2; s++)
		{
			if (nx.slot_page[s] == 0xFF)
			{
				nx.rd[s] = nx.wr[s] = nx.ram + (size_t) ((nx.nr04_bank << 1) | s) * 8192;
			}
		}
	}
	// Layer 2's mapping (port 0x123B; mmu.cpp's layer2_route_, zxnext.vhd:2966-2971): writes (bit 0) and reads (bit 2)
	// at 0x0000-0x3FFF of Layer 2's 16 KB bank segment + offset (the shadow's banks with bit 3), or with segment 3,
	// its first 48 KB at 0x0000-0xBFFF; a bank sum of 0x70 or more reaches no SRAM
	if (nx.port_123b & 5)
	{
		const unsigned bank = (nx.port_123b & 8) ? nx.l2_shadow : nx.l2_bank, seg = nx.port_123b >> 6;
		for (int s = 0; s < (seg == 3 ? 6 : 2); s++)
		{
			const unsigned sum = bank + (seg == 3 ? (unsigned) (s >> 1) : seg) + nx.l2_map_offset;
			const unsigned page = sum * 2 + (unsigned) (s & 1) + (nx.rom_in_sram ? 0x20 : 0);
			uint8_t *p = sum >= 0x70 ? nx.sink : nx.ram + (size_t) page * 8192;
			if (nx.port_123b & 1) nx.wr[s] = p;
			if (nx.port_123b & 4) nx.rd[s] = p;
		}
	}
	// DivMMC above both in slots 0 and 1 (the SRAM arbiter, zxnext.vhd:3084-3099): its ROM, or RAM bank 3 with
	// MAPRAM, read-only at 0x0000; the selected RAM bank at 0x2000, read-only when it is MAPRAM's bank 3
	if (nx.dm_map)
	{
		const bool mapram = nx.dm_ctl & 0x40;
		const unsigned bank = nx.dm_ctl & 15;
		nx.rd[0] = mapram ? nx.ram + DM_RAM + 3 * 8192 : nx.ram + DM_ROM;
		nx.wr[0] = nx.sink;
		nx.rd[1] = nx.ram + DM_RAM + bank * 8192;
		nx.wr[1] = mapram && bank == 3 ? nx.sink : nx.rd[1];
	}
	// the Multiface above DivMMC (zxnext.vhd 3028-3036): its ROM read-only at 0x0000, its RAM at 0x2000
	if (nx.mf_enable)
	{
		nx.rd[0] = nx.ram + MF_ROM;
		nx.wr[0] = nx.sink;
		nx.rd[1] = nx.wr[1] = nx.ram + MF_RAM;
	}
	// the 28 MHz read wait (mmu.h's sram_read_wait28_): SRAM, the ROM in it and bank 5's BRAM wait; bank 7's
	// BRAM has its own port, and a page nothing answers has no SRAM request
	for (int s = 0; s < 8; s++)
	{
		nx.rwait[s] = nx.div == 1 && nx.rd[s] != nx.bram7 && nx.rd[s] != nx.sink && nx.rd[s] != nx.open_bus;
	}
	// the slots whose writes reach a screen's bytes, at any speed (z80emu's writes and the DMA's; jnext's Mmu::write
	// records them all for its attribute_mux.h)
	const uint8_t *const b5 = nx.rom_in_sram ? nx.bram5 : nx.ram + 10 * 8192, *const b7 = nx.rom_in_sram ? nx.bram7
										  : nx.ram + 14 * 8192;
	for (int s = 0; s < 8; s++)
	{
		nx.ula_wr[s] = nx.wr[s] == b5 || nx.wr[s] == b7;
	}
	nx_l2_wr_flags ();
	TmWrFlags ();
	// the boot ROM above everything for reads (zxnext.vhd:1856, its 8 KB mirrored); writes, and the wait, are the
	// access's beneath
	if (nx.boot_rom_on && nx.boot_rom != 0)
	{
		nx.rd[0] = nx.rd[1] = (uint8_t *) nx.boot_rom;
	}
	// the SRAM latch's reads (nx.h): a floating slot reads the latch; every read the SRAM serves loads it, the BRAMs'
	// don't (jnext's mmu.h). The boot ROM's reads load its own byte, where the hardware loads the SRAM's beneath
	// (not confirmed that any program sees it). A slot starting to float ends z80emu's run after this instruction, so the
	// next runs the latch build (nx_z80latch.c), whose opcode fetch loads the latch before any floating read
	bool floating = false;
	for (int s = 0; s < 8; s++)
	{
		const bool f = nx.rd[s] == nx.open_bus || nx.rd[s] == nx.sink;
		nx.lrd[s] = f ? &nx.latch : nx.rd[s];
		nx.lmask[s] = f ? 0 : 0x1FFF;
		nx.lto[s] = f || nx.rd[s] == nx.bram5 || nx.rd[s] == nx.bram5 + 8192 || nx.rd[s] == nx.bram7 ? &nx.latch_sink
												      : &nx.latch;
		floating |= f;
	}
	if (floating && !nx.floating) nx_cpu_break = 1;
	nx.floating = floating;
}

// The legacy ports' paging (mmu.cpp's apply_paging_update_, apply_legacy_paging_, apply_plus3_special_paging_):
// the +3's all-RAM configurations with 0x1FFD bit 0, otherwise the ROM in slots 0 and 1 (MMU 0xFF) and the bank of
// 0x7FFD (extended by 0xDFFD) in slots 6 and 7; rom_only: only the ROM's slots (NR 0x8E without its bank bit)
static void Paging (bool rom_only);

void nx_rom3_handover (void)
{
	nx.port_7ffd |= 0x10;					// only the ROM's two bits, as jnext: ROM = 1FFD(2), 7FFD(4)
	nx.port_1ffd |= 0x04;
	Paging (true);
}

static void Paging (bool rom_only)
{
	static const uint8_t Special[4][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {4, 5, 6, 3}, {4, 7, 6, 3}};
	const bool special = nx.port_1ffd & 1;
	if (special)
	{
		for (int seg = 0; seg < 4; seg++)
		{
			const uint8_t bank = Special[(nx.port_1ffd >> 1) & 3][seg];
			nx.slot_page[2 * seg] = (uint8_t) (bank * 2);
			nx.slot_page[2 * seg + 1] = (uint8_t) (bank * 2 + 1);
		}
	}
	else
	{
		if (nx.p3_special_old)
		{
			nx.slot_page[2] = 0x0A; nx.slot_page[3] = 0x0B; nx.slot_page[4] = 0x04; nx.slot_page[5] = 0x05;
		}
		if (!rom_only || nx.p3_special_old)
		{
			const unsigned bank = ((nx.port_dffd & 15u) << 3) | (nx.port_7ffd & 7u);
			nx.slot_page[6] = (uint8_t) (bank * 2);
			nx.slot_page[7] = (uint8_t) (bank * 2 + 1);
		}
		nx.slot_page[0] = nx.slot_page[1] = 0xFF;
	}
	nx.p3_special_old = special;
	MapSlots ();
}

// ---- DivMMC's automap (divmmc.cpp's decode_m1_ and check_automap; divmmc.vhd:120-148, zxnext.vhd:2892-2908)

static bool s_DmNext;			// the hold this M1 leaves

static void DivDecode (unsigned pc, bool *instant, bool *delayed, bool *off)
{
	const uint8_t b8 = nx.nr[0xB8], b9 = nx.nr[0xB9], ba = nx.nr[0xBA], bb = nx.nr[0xBB];
	// the ROM3-conditional path: ROM 3 in the slot (MMU 0xFF), Layer 2 not mapped for reads; while the alternate ROM
	// is read, its half (alt_128_n) in place of ROM 3 (zxnext.vhd 3138, jnext's GH #282: the alt ROM's 48K half)
	const bool alt_read = (nx.nr[0x8C] & 0xC0) == 0x80 && !nx.config_mode;
	const bool rom3 = nx.slot_page[pc >> 13] == 0xFF && (alt_read ? AltRom128n () : Rom3 ()) && !(nx.port_123b & 4);
	if (pc <= 0x38 && (pc & 7) == 0 && (b8 & (1 << (pc >> 3))))
	{
		const unsigned i = pc >> 3;
		if (((b9 >> i) & 1) || rom3)
		{
			if ((ba >> i) & 1) *instant = true;
			else *delayed = true;
		}
		return;
	}
	if (pc == 0x0066 && nx.dm_button)		// the DRIVE button's NMI (divmmc.vhd 120-121): NR 0xBB bit 1 instant,
	{						// bit 0 delayed
		if (bb & 0x02) *instant = true;
		if (bb & 0x01) *delayed = true;
	}
	if (rom3)
	{
		if (((bb & 0x04) && pc == 0x04C6) || ((bb & 0x08) && pc == 0x0562) || ((bb & 0x10) && pc == 0x04D7)
		    || ((bb & 0x20) && pc == 0x056A))
		{
			*delayed = true;
		}
		if ((bb & 0x80) && (pc >> 8) == 0x3D)
		{
			*instant = true;
		}
	}
	if ((bb & 0x40) && pc >= 0x1FF8 && pc <= 0x1FFF)
	{
		*off = true;
	}
}

static inline bool NmiActive (void);

// Before an opcode fetch below 0x4000: what answers the fetch (CONMEM, the hold, an instant entry); 1 when
// what answers the rest of the instruction differs (nx_divmmc_m1_done after the fetch)
int nx_divmmc_m1 (unsigned pc)
{
	bool instant = false, delayed = false, off = false;
	if (nx.dm_hold && nx.dm_button)				// held: the button's part done (divmmc.vhd 112-113)
	{
		nx.dm_button = false;
		if (NmiActive ()) nx_cpu_break = 1;		// RaspMetal: the NMI's hold may end here
	}
	if ((nx.nr[0x0A] & 0x10) && !nx.mf_enable)		// the Multiface's memory on: no entry, no unmap
	{
		DivDecode (pc, &instant, &delayed, &off);
		s_DmNext = instant || delayed || (nx.dm_hold && !off);
	}
	else
	{
		s_DmNext = nx.dm_hold;
	}
	const bool conmem = nx.dm_ctl & 0x80, fetch = conmem || nx.dm_hold || instant;
	bool remap = fetch != nx.dm_map;
	nx.dm_map = fetch;
	if (pc == 0x0066)
	{
		if (nx.nmi_state == NX_NMI_FETCH) nx.nmi_state = NX_NMI_HOLD;	// the arbiter: the NMI's fetch (zxnext.vhd 2135)
		if (nx.mf_nmi_active && !nx.mf_enable && (nx.nr[0x83] & 0x02))	// the Multiface: this fetch from its ROM on
		{								// (multiface.vhd 169-186)
			nx.mf_enable = true;
			remap = true;
		}
	}
	if (remap) MapSlots ();
	return s_DmNext != nx.dm_hold || (conmem || s_DmNext) != fetch;
}

void nx_divmmc_m1_done (void)
{
	if (nx.dm_hold != s_DmNext && NmiActive ()) nx_cpu_break = 1;	// RaspMetal: the NMI's hold may end here
	nx.dm_hold = s_DmNext;
	const bool map = (nx.dm_ctl & 0x80) || nx.dm_hold;
	if (map != nx.dm_map)
	{
		nx.dm_map = map;
		MapSlots ();
	}
}

void nx_divmmc_retn (void)			// RETN, after its pop: the Multiface's NMI over (multiface.vhd 144, 178), else
{
	if (NmiActive ()) nx_cpu_break = 1;		// RaspMetal: the NMI's hold ends after this instruction						// DivMMC's automap ends (divmmc.vhd's i_retn_seen; ignored while the Multiface is)
	if (nx.mf_enable || nx.mf_nmi_active)
	{
		nx.mf_nmi_active = false;
		if (nx.mf_enable)
		{
			nx.mf_enable = false;
			MapSlots ();
		}
		return;
	}
	nx.dm_button = false;
	if (nx.dm_hold)
	{
		s_DmNext = false;
		nx_divmmc_m1_done ();
	}
}

// ---- the NMI (zxnext.vhd 2089-2170: jnext's nmi_source.cpp, multiface.cpp). A press (a button, NR 0x02's
// bit 3 or 2) is taken after the instruction slot it falls in, when NR 0x06 enables it: the Multiface's latch unless
// CONMEM or DivMMC holds, DivMMC's unless the Multiface is active. The latch drops /NMI (the CPU takes it at the next
// boundary, before /INT) and strobes its device: the Multiface's NMI active and visible, or DivMMC's button NMI. The
// fetch at 0x0066 holds the arbiter while its device does (the Multiface's NMI active, DivMMC's automap or button);
// then it ends, and is idle a slot later. Not here: the expansion bus's NMI, the I/O trap (NR 0xD8), the stackless
// NMI (NR 0xC0 bit 3)

enum { P_MF_BTN = 1, P_DM_BTN = 2, P_MF_SW = 4, P_DM_SW = 8 };
static bool s_NmiPending;			// /NMI fell: the CPU's acknowledge at the next boundary

static inline bool NmiActive (void)
{
	return nx.nmi_press != 0 || nx.nmi_state != NX_NMI_IDLE;
}

void nx_nmi_button (int button)
{
	if (button == NX_NMI_MF) nx.nmi_press |= P_MF_BTN;
	else if (button == NX_NMI_DRIVE && (nx.nr[0x83] & 0x01)) nx.nmi_press |= P_DM_BTN;	// DivMMC's ports on
}

// The FPGA's hotkeys, between frames (zxnext.vhd 6340-6371 as jnext's
// emu_fnkeys.h and on_hotkey_f1/f4 cite it; NR 0x06 as nextreg.txt). F1 a hard reset (power on again at the frame's
// end); F4 a soft reset, not in configuration mode, the reset count moved on as NR 0x02's; F3 50/60 Hz (NR 0x05 bit
// 2) while NR 0x06 bit 5 allows it; F8 the next CPU speed (NR 0x07) while NR 0x06 bit 7 does. F2 (the scandoubler),
// F7 (scanlines), F5 and F6 (the expansion bus) mean nothing here; F9 and F10 are nx_nmi_button's
void nx_hotkey (int f)
{
	switch (f)
	{
	case 1:
		s_ResetPending = 2;
		nx_cpu_break = 1;
		break;
	case 4:
		if (nx.config_mode) break;
		nx.reset_type = (uint8_t) (((nx.reset_type >> 2) & 1) << 1 | (((nx.reset_type >> 1) | nx.reset_type) & 1));
		s_ResetPending = 1;
		nx_cpu_break = 1;
		break;
	case 3:
		if (nx.nr[0x06] & 0x20) nx_nextreg_write (0x05, (uint8_t) (nx.nr[0x05] ^ 0x04));
		break;
	case 8:
		if (nx.nr[0x06] & 0x80) nx_nextreg_write (0x07, (uint8_t) ((nx.nr[0x07] + 1) & 3));
		break;
	default:
		break;
	}
}

static void MfReset (void)
{
	nx.mf_nmi_active = false;
	nx.mf_invisible = true;
	if (nx.mf_enable)
	{
		nx.mf_enable = false;
		MapSlots ();
	}
}

static void NmiReset (void)
{
	nx.nmi_state = NX_NMI_IDLE;
	nx.nmi_press = 0;
	nx.nmi_mf = nx.nmi_dm = nx.nmi_pend_mf = nx.nmi_pend_dm = false;
	nx.dm_button = false;
	nx.nmi_stackless = false;
	s_NmiPending = false;
	MfReset ();
}

int nx_stackless_retn (unsigned *pc)		// a RETN or RETI after a stackless NMI: NR 0xC3:C2 as they are now, once
{						// (jnext's fuse_z80_retn; zxnext.vhd 2050-2085)
	if (!nx.nmi_stackless || !(nx.im2_c0 & 8)) return 0;
	nx.nmi_stackless = false;
	*pc = (unsigned) (nx.nr[0xC2] | (nx.nr[0xC3] << 8));
	return 1;
}

static void NmiTick (void)			// after an instruction slot: the arbiter (jnext's NmiSource::tick)
{
	const uint8_t press = nx.nmi_press;
	nx.nmi_press = 0;
	if (nx.config_mode)
	{
		nx.nmi_mf = nx.nmi_dm = false;
		nx.nmi_state = NX_NMI_IDLE;
		return;
	}
	if (!nx.nmi_mf && !nx.nmi_dm)
	{
		const bool mf = (press & (P_MF_BTN | P_MF_SW)) && (nx.nr[0x06] & 0x08);
		const bool dm = (press & (P_DM_BTN | P_DM_SW)) && (nx.nr[0x06] & 0x10);
		nx.nmi_mf = mf && !(nx.dm_ctl & 0x80) && !(nx.dm_hold || nx.dm_button);
		nx.nmi_dm = !nx.nmi_mf && dm && !(nx.mf_enable || nx.mf_nmi_active);
	}
	switch (nx.nmi_state)
	{
	case NX_NMI_IDLE:
		if (nx.nmi_mf || nx.nmi_dm)
		{
			nx.nmi_state = NX_NMI_FETCH;
			if (nx.nmi_mf && (nx.nr[0x83] & 0x02) && !nx.mf_nmi_active)	// the Multiface's button
			{
				nx.mf_nmi_active = true;
				nx.mf_invisible = false;
			}
			if (nx.nmi_dm && (nx.nr[0x83] & 0x01) && (nx.nr[0x0A] & 0x10)) nx.dm_button = true;
			s_NmiPending = true;
		}
		break;
	case NX_NMI_HOLD:
		if (!(nx.nmi_mf ? nx.mf_nmi_active : (nx.dm_hold || nx.dm_button))) nx.nmi_state = NX_NMI_END;
		break;
	case NX_NMI_END:
		nx.nmi_state = NX_NMI_IDLE;
		nx.nmi_mf = nx.nmi_dm = false;
		break;
	default:
		break;
	}
}

// The Multiface's ports (multiface.vhd 105-163, jnext's multiface.cpp; NR 0x0A bits 7:6 its type, NR 0x83 bit 1 its
// enable): an IN of its enable port shows its memory unless invisible (its readback then), of its disable port hides
// it (+3: its NMI over too); an OUT ends its NMI (the +3's enable port, the 128's disable port: invisible again)
static int MfPort (uint16_t port, bool write)	// a read's readback, -1 none
{
	if (!(nx.nr[0x83] & 0x02)) return -1;
	const unsigned type = nx.nr[0x0A] >> 6;
	const uint8_t lo = (uint8_t) port, en = type == 0 ? 0x3F : type == 1 ? 0xBF : 0x9F;
	const uint8_t dis = type == 0 ? 0xBF : type == 1 ? 0x3F : 0x1F;
	if (lo != en && lo != dis) return -1;
	const bool p3 = type == 0, invisible = nx.mf_invisible && type != 3, was = nx.mf_enable;
	int r = -1;
	if (write)
	{
		nx.mf_nmi_active = false;
		if ((lo == en) == p3) nx.mf_invisible = true;
	}
	else if (lo == en)
	{
		nx.mf_enable = !invisible;
		if (nx.mf_enable && type != 3)		// the readback (zxnext.vhd 4310-4322)
		{
			if (!p3) r = ((nx.port_7ffd & 8) << 4) | 0x7F;
			else switch (port >> 12)
			{
			case 0x1: r = ((nx.nr[0x81] & 8) ? (nx.port_1ffd & 8) : 0) | (nx.port_1ffd & 7);	break;
			case 0x7: r = nx.port_7ffd;							break;
			case 0xD: r = (nx.port_dffd & 0x40) | (nx.port_dffd & 0x1F);				break;
			case 0xE: r = 0;								break;	// 0xEFF7: not here
			default:  r = nx.border & 7;							break;
			}
		}
	}
	else
	{
		nx.mf_enable = false;
		if (p3) nx.mf_nmi_active = false;
	}
	if (nx.mf_enable != was) MapSlots ();
	return r;
}

// ---- the raster: the copper's and NR 0x1E's line count (emulator.cpp's copper_position_at_)

// The count is loaded from NR 0x64 once a frame, at the display's first line (hc_ula 0 of raw line min_vactive:
// zxula_timing.vhd 457-462): before that point it counts from the last frame's load, so a write lands at the next
// load (jnext's GH #290; Captain Square Jaw's line interrupt)
static inline uint32_t CvcReloadMc (void)
{
	return nx.min_vactive * nx.mcpl + nx.hc_ula_zero * 4;
}

static inline int Cvc (uint32_t mc, int *hc)
{
	const uint32_t shifted = (mc + nx.mcpf - nx.hc_ula_zero * 4) % nx.mcpf;
	if (hc != 0)
	{
		*hc = (int) ((shifted % nx.mcpl) >> 2);
	}
	const int uline = (int) (shifted / nx.mcpl);
	const int cvc = (uline - (int) nx.min_vactive + (int) nx.lpf) % (int) nx.lpf;
	return (cvc + (mc >= CvcReloadMc () ? nx.cvc_after : nx.cvc_before)) % (int) nx.lpf;
}

// ---- the palette's write port (palette.cpp)

static void PalWrite (uint16_t rgb333, uint8_t priority)
{
	const int bank = nx.pal_target >= 4, kind = nx.pal_target & 3;
	static const int Kind[4] = {NX_PAL_ULA, NX_PAL_L2, NX_PAL_SPR, NX_PAL_TM};
	nx.pal[Kind[kind]][bank][nx.pal_index] = rgb333;
	nx.pal_prio[Kind[kind]][bank][nx.pal_index] = priority & 3;	// every palette's, read back (jnext's)
	nx_palette_entry (Kind[kind], bank, nx.pal_index);
	if (!nx.pal_no_inc)
	{
		nx.pal_index++;
	}
}

static uint16_t Rgb8To333 (uint8_t v)
{
	const unsigned b2 = v & 3;
	return (uint16_t) ((((v >> 5) & 7) << 6) | (((v >> 2) & 7) << 3) | (b2 << 1) | ((b2 >> 1) | (b2 & 1)));
}

static void ClipWrite (int which, nx_clip_t *c, uint8_t v)
{
	switch (nx.clip_idx[which] & 3)
	{
	case 0:	c->x1 = v;	break;
	case 1:	c->x2 = v;	break;
	case 2:	c->y1 = v;	break;
	default: c->y2 = v;	break;
	}
	nx.clip_idx[which] = (nx.clip_idx[which] + 1) & 3;
}

static inline uint32_t TmBase (uint8_t v)
{
	return ((v & 0x80) ? NX_BANK7 : 0) | ((uint32_t) (v & 0x3F) << 8);
}

// ---- the NextREGs (emulator.cpp's handlers)

// The ULA interrupt's enable (NR 0x22 bit 2 inverted, NR 0xC4 bit 0) set at master cycle now. Its request is a single
// pulse at the frame's edge (zxula_timing.vhd's int_ula, 7 MHz), taken by the pulse or the IM2 controller only if
// enabled then (zxnext.vhd 1941-1950, 2017-2030; im2_peripheral's int_en with int_req): the requests up to now with the
// enable they had, and an enable set after the edge has no request this frame (Shaeon: it was raised late, at the
// enable. NextZXOS enables it with NEXTREG 0xC4,0x81 at 0x5BE9 just below its stack; the interrupt taken there by ROM 3,
// with DivMMC's entry at 0x0038 off (NR 0xB8 = 0, as nextzxos/tzxload.bas sets it), pushed over that code: the TZX
// loader's 128K mode crashed)
static void UlaIntEnable (bool on, uint32_t now)
{
	RequestsTo (now);
	if (nx.ula_int_off && on && now >= UlaTe ()) s_FrameReq = true;	// its edge passed while masked
	nx.ula_int_off = !on;
}

// The line interrupt's line set at master cycle now: a line the raster has passed this frame waits for the next (the
// compare is made as the raster goes: zxula_timing.vhd 567-583); in the pulse's window or ahead, as before
static void LineRearm (uint32_t now)
{
	s_LineMc = LineIntMc ();
	s_LineReq = now >= s_LineMc + INT_T * nx.div;
	nx_cpu_break = 1;		// the run ends after this instruction, its stop set again at the new line's edge
}

// NR 0x09 bit 4, the sprites' tie (sprites.vhd's mirror_tie; jnext's sprites.cpp): the sprite number set through
// NR 0x34 or NR 0x75-0x79 moves port 0x57's attribute cursor and port 0x5B's pattern address (sprite N's pattern, bit 7
// its half); port 0x303B's and port 0x57's next sprite move NR 0x34's
static void SprTieFromNr (void)
{
	nx.spr_slot = nx.spr_nr_slot & 0x7F;
	nx.spr_byte = 0;
	nx.spr_pat_msb = nx.spr_nr_slot >> 7;
	nx.spr_pat_addr = (uint16_t) (((nx.spr_nr_slot & 0x3F) << 8) | (nx.spr_pat_msb << 7));
}

static void SprTieFromPort (void)
{
	if (nx.nr[0x09] & 0x10) nx.spr_nr_slot = (uint8_t) ((nx.spr_slot & 0x7F) | (nx.spr_pat_msb << 7));
}

static void CopperTo (uint32_t mc);

// RaspMetal: a copper instruction's class for the passing table (CuTable): 0 one that matters (a WAIT,
// a MOVE that does something), 1 a NOP (one cycle), 2 a MOVE to a read-only register, 3 a MOVE to NR 0x7F (two cycles).
// A rewrite that keeps every class (a MOVE's value: Table Tennis rewrites its DAC MOVEs every frame) keeps the table
static uint8_t CuClass (uint16_t ins)
{
	if (ins & 0x8000) return 0;
	const uint8_t reg = (ins >> 8) & 0x7F;
	if (reg == 0) return 1;
	if (reg == 0x7F) return 3;
	return reg == 0x01 || reg == 0x0E || reg == 0x0F || reg == 0x1E || reg == 0x1F ? 2 : 0;
}

// A timed NextREG write that lands past the end of the line whose row is drawn next (the CPU's last instruction or the
// DMA's last byte runs over it) waits until that row is drawn, then lands with its own time: a row shows the
// registers as its line ended, as jnext draws it (Derby Day's fallback colour written at a line's first cycles)
#define NR_HELD 16
static struct { uint32_t mc; uint8_t r, v, src; } s_NrHeld[NR_HELD];
static unsigned s_NrHeldN;
static uint32_t s_LineEnd = ~0u;		// the end of the line whose row is drawn next (none outside the frame's lines)

static void NrHeldLand (void)
{
	s_LineEnd = ~0u;
	for (unsigned i = 0; i < s_NrHeldN; i++)
	{
		nx_dac_src = s_NrHeld[i].src;
		nx_nr_mc = s_NrHeld[i].mc;
		nx_nextreg_write (s_NrHeld[i].r, s_NrHeld[i].v);
	}
	nx_dac_src = 0;
	s_NrHeldN = 0;
}

void nx_nextreg_write (uint8_t r, uint8_t v)
{
	if (nx_nr_mc != ~0u && nx_nr_mc >= s_LineEnd && nx_dac_src != 2 && r != 0x02 && s_NrHeldN < NR_HELD)
	{
		s_NrHeld[s_NrHeldN].mc = nx_nr_mc;
		s_NrHeld[s_NrHeldN].r = r;
		s_NrHeld[s_NrHeldN].v = v;
		s_NrHeld[s_NrHeldN].src = nx_dac_src;
		s_NrHeldN++;
		nx_nr_mc = ~0u;
		return;
	}
	const uint32_t now = nx_nr_mc != ~0u ? nx_nr_mc : nx.mc;
	if (nx_nr_mc != ~0u && nx_dac_src != 2)		// a timed write by the CPU or the DMA: the copper first runs up to
	{						// it, so the two land in their order within a line (Next on Tap's
		CopperTo (now);				// copper rewritten by the CPU mid-line)
	}
	nx_nr_mc = ~0u;
	if (NmiActive ()) nx_cpu_break = 1;		// RaspMetal: during an NMI, the arbiter ticked after it (presses,
							// configuration mode)
	if (r <= 0x01 || r == 0x0E || r == 0x0F || r == 0x1E || r == 0x1F)	// identification, the raster: read-only
	{
		return;
	}
	if (r == 0xC6 || r == 0x0B) UartTo (now);		// the UARTs' events so far with the enables they had
	const uint8_t old = nx.nr[r];
	nx.nr[r] = v;
#ifdef NX_TRACE_BOOT
	if (r <= 0x0B || r == 0x8C || r == 0x8E) fprintf (stderr, "f%u mc%u NR %02x = %02x\n", nx.frame, nx.mc, r, v);
#endif
	switch (r)
	{
	case 0x02:								// the resets (emulator.cpp's NR 0x02 handler)
		if (v & 1)						// the reset count: 100, 010, 001 (zxnext.vhd:1732-1739)
		{
			nx.reset_type = (uint8_t) (((nx.reset_type >> 2) & 1) << 1 | (((nx.reset_type >> 1) | nx.reset_type) & 1));
		}
		if (v & 3)
		{
			s_ResetPending = (v & 2) ? 2 : 1;
			nx_cpu_break = 1;
			nx_esxdos_leave ();			// in quick mode, the program gone back to NextZXOS
		}
		if (v & 0x08)						// the Multiface's NMI by software (zxnext.vhd 3829-3864),
		{							// taken after this instruction; read back pending while
			nx.nmi_press |= P_MF_SW;			// the arbiter is idle or fetching
			if (nx.nmi_state <= NX_NMI_FETCH) nx.nmi_pend_mf = true;
			nx_cpu_break = 1;
		}
		else nx.nmi_pend_mf = false;
		if (v & 0x04)						// DivMMC's
		{
			nx.nmi_press |= P_DM_SW;
			if (nx.nmi_state <= NX_NMI_FETCH) nx.nmi_pend_dm = true;
			nx_cpu_break = 1;
		}
		else nx.nmi_pend_dm = false;
		break;
	case 0x0A:							// the Multiface's type (bits 7:6): in configuration mode only
		if (!nx.config_mode) nx.nr[0x0A] = (uint8_t) ((v & 0x3F) | (old & 0xC0));
		break;
	case 0x83:
		if (!(v & 0x02)) MfReset ();				// the Multiface off: its flip-flops held in reset
		break;
	case 0x03:								// the machine type and timing, the boot ROM off
	{
		const bool was_config = nx.config_mode;
		if (nx.boot_rom_on)
		{
			nx.boot_rom_on = false;
			MapSlots ();
		}
		if ((v & 0x80) && !nx.dt_lock && !(v & 0x08))		// the timing, from the next frame
		{
			static const uint8_t Timing[8] = {NX_TIMING_48, NX_TIMING_48, NX_TIMING_128, NX_TIMING_PLUS3,
							  NX_TIMING_PENTAGON, NX_TIMING_PLUS3, NX_TIMING_PLUS3, NX_TIMING_PLUS3};
			nx.timing_next = Timing[(v >> 4) & 7];
			if (nx.timing_next == NX_TIMING_PENTAGON)
			{
				nx.nr[0x05] &= (uint8_t) ~0x04;			// the Pentagon at 50 Hz only
			}
		}
		nx.dt_lock ^= (v >> 3) & 1;
		if (was_config && (v & 7) >= 1 && (v & 7) <= 4)		// the machine type, set in configuration mode
		{
			nx.nr03_type = v & 7;
			nx.mtype = v & 7;
		}
		if ((v & 7) == 7) nx.config_mode = true;		// configuration mode: 111 on, 000 unchanged, else off
		else if ((v & 7) != 0) nx.config_mode = false;
		MapSlots ();
		break;
	}
	case 0x04: nx.nr04_bank = v & 0x7F; MapSlots ();					break;
	case 0x07:							// the speed, from the end of this instruction
	{								// (zxnext.vhd:5796-5828, jnext's bus-idle commit)
		static const uint8_t Div[4] = {8, 4, 2, 1};
		nx.div_next = Div[v & 3];
		if (nx.div_next != nx.div) nx_cpu_break = 1;
		break;
	}
	case 0x11:	// the video timing (Shaeon): set in config mode only, 7 (HDMI) kept as 0 (zxnext.vhd 5208-5217, 5926-5927);
			// the Issue 2 board we report (NR 0x0F = 0) keeps bit 0 (zxnext_top_issue2.vhd:40, as jnext 1.5.1)
		nx.nr[0x11] = nx.config_mode ? ((v & 7) == 7 ? 0 : (uint8_t) (v & 1)) : old;
		break;
	case 0x12: nx_l2_reg_write (now); nx.l2_bank = v & 0x7F; MapSlots ();		break;
	case 0x13: nx.l2_shadow = v & 0x7F; MapSlots ();				break;
	case 0x14: nx.transp_rgb = v;							break;
	case 0x15:
		nx.spr_on = v & 1; nx.spr_over_border = v & 2; nx.prio = (v >> 2) & 7;
		nx.spr_border_clip = v & 0x20; nx.spr_zero_on_top = v & 0x40;
		break;
	case 0x16: nx_l2_reg_write (now); nx.l2_sx = (uint16_t) ((nx.l2_sx & 0x100) | v);	break;
	case 0x17: nx_l2_reg_write (now); nx.l2_sy = v;					break;
	case 0x18: ClipWrite (0, &nx.l2_clip, v);					break;
	case 0x19: ClipWrite (1, &nx.spr_clip, v);					break;
	case 0x1A: ClipWrite (2, &nx.ula_clip, v);					break;
	case 0x1B: ClipWrite (3, &nx.tm_clip, v);					break;
	case 0x1C:
		for (int k = 0; k < 4; k++) if (v & (1 << k)) nx.clip_idx[k] = 0;
		break;
	case 0x22:
		UlaIntEnable (!(v & 4), now);	// before the line's enable changes: its requests up to now with the old one
		nx.line_int_on = v & 2;
		nx.line_int_target = (uint16_t) ((nx.line_int_target & 0xFF) | ((v & 1) << 8));
		LineRearm (now);
		break;
	case 0x23:
		nx.line_int_target = (uint16_t) ((nx.line_int_target & 0x100) | v);
		LineRearm (now);
		break;
	// the IM2 interrupt controller (jnext's emulator.cpp 4530-4620, zxnext.vhd 3610-3625): NR 0xC0 the mode and the
	// vector; NR 0xC4 the ULA's enable (bit 0, NR 0x22 bit 2 inverted) and the line's (bit 1, NR 0x22 bit 1); NR 0xC8
	// the status, a 1 clearing it; NR 0xC5 the CTC's channels' enables (their control words' bit 7), NR 0xC9 their
	// status; the UARTs' enables kept (no UART here yet)
	case 0xC0:
		RequestsTo (now);	// those due raised in the mode they came in (z80cpp asks for /INT only with
		nx.im2_c0 = v & 0xE9;	// interrupts on: a request due under DI, raised after the switch, was a phantom)
		if (!(v & 8)) nx.nmi_stackless = false;	// the stackless NMI's return abandoned (z80_cpu.cpp's boundary check)
		nx_cpu_break = 1;	// the run ended after this instruction (the DMA delay's latch)
		if (!(v & 1))						// pulse mode: every device back to S_0
		{
			memset (nx.im2_dev, 0, sizeof nx.im2_dev);
		}
		break;
	case 0xC5: nx_ctc_advance (now); nx_ctc_set_int_en (v); nx_cpu_break = 1;	break;	// the stop again
	// the DACs: NR 0x08 bit 3 their enable (soundrive.vhd's reset: 0x80 when it goes off); NR 0x2C-0x2E their
	// mirrors (B; A and D; C)
	case 0x08:
		if ((old & 0x08) && !(v & 0x08)) for (int ch = 0; ch < 4; ch++) nx_sound_dac (ch, 0x80, now);
		if (v & 0x80) nx.port_7ffd &= (uint8_t) ~0x20;	// bit 7: paging unlocked (zxnext.vhd:3654-3656, as jnext's)
		break;
	case 0x2C: case 0x2D: case 0x2E:
		if (nx.nr[0x08] & 0x08)
		{
			const uint8_t src = nx_dac_src;
			if (src == 0) nx_dac_src = 3;			// the CPU through a NextREG (nxrun's logs)
			if (r == 0x2C) nx_sound_dac (1, v, now);
			else if (r == 0x2E) nx_sound_dac (2, v, now);
			else { nx_sound_dac (0, v, now); nx_sound_dac (3, v, now); }
			nx_dac_src = src;
		}
		break;
	case 0xC9: nx.im2_ctc_status &= (uint8_t) ~(v & 0x0F); nx_cpu_break = 1;	break;
	case 0xC4:
		nx.c4_expbus = v & 0x80;
		UlaIntEnable (v & 1, now);
		nx.line_int_on = v & 2;
		nx.nr[0x22] = (uint8_t) ((nx.nr[0x22] & ~6) | (v & 2) | ((v & 1) ? 0 : 4));
		nx.port_ff = (uint8_t) ((nx.port_ff & 0xBF) | ((v & 1) ? 0 : 0x40));
		LineRearm (now);
		break;
	case 0xC8:
		nx.im2_status &= (uint8_t) ~(v & 3);
		nx_cpu_break = 1;		// the run's stop set again
		break;
	case 0xCC: case 0xCD: case 0xCE:	// the DMA delay's enables (DmaDelayEn): the CPU's run ended after this
		nx_cpu_break = 1;		// instruction, so the delay is taken at its end
		break;
	case 0xC6: nx_cpu_break = 1;							break;	// the UARTs' enables
	case 0xCA:								// the UARTs' status cleared (zxnext.vhd 1952-1954)
		UartTo (now);
		nx.im2_uart_status &= (uint8_t) ~(((v & 0x03) ? 1 : 0) | ((v & 0x30) ? 2 : 0) | ((v & 0x04) ? 4 : 0)
						  | ((v & 0x40) ? 8 : 0));
		nx_cpu_break = 1;		// the run's stop set again
		break;
	case 0x64:								// the count's offset, at its next load
		if (now < CvcReloadMc ()) nx.cvc_after = v;
		LineRearm (now);
		break;
	// the joysticks' keymap (zxnext.vhd:6294-6324, jnext's write_nr_28/29/2b): NR 0x28 bit 7 selects it, bit 0 the
	// address's bit 8; NR 0x29 its low byte; NR 0x2B a user-defined cell (the address's bits 4, 3:0: the left's cells
	// 16-31, the right's 48-63), the address then counting on
	case 0x28: nx.joy_km_sel = v >> 7; nx.joy_km_addr = (uint16_t) ((nx.joy_km_addr & 0xFF) | ((v & 1) << 8));	break;
	case 0x29: nx.joy_km_addr = (uint16_t) ((nx.joy_km_addr & 0x100) | v);				break;
	case 0x2B:
		if (nx.joy_km_sel) nx.joy_keymap[((nx.joy_km_addr & 0x10) << 1) | 0x10 | (nx.joy_km_addr & 0x0F)] = v & 0x3F;
		nx.joy_km_addr = (uint16_t) ((nx.joy_km_addr + 1) & 0x1FF);
		break;
	case 0x2F: nx.tm_sx = (uint16_t) ((nx.tm_sx & 0xFF) | ((v & 3) << 8));		break;
	case 0x30: nx.tm_sx = (uint16_t) ((nx.tm_sx & 0x300) | v);			break;
	case 0x31: nx.tm_sy = v;							break;
	case 0x34:								// the sprite number, bit 7 the pattern half; with NR
		nx.spr_nr_slot = v;						// 0x09's tie, ports 0x57's and 0x5B's follow
		if (nx.nr[0x09] & 0x10) SprTieFromNr ();
		break;
	case 0x35: case 0x36: case 0x37: case 0x38: case 0x39:
		nx.spr_attr[nx.spr_nr_slot & 0x7F][r - 0x35] = v;
		nx.spr_dirty = true;
		break;
	case 0x75: case 0x76: case 0x77: case 0x78: case 0x79:			// the same, then the next sprite after
		nx.spr_attr[nx.spr_nr_slot & 0x7F][r - 0x75] = v;		// each of them (zxnext.vhd's
		nx.spr_dirty = true;						// nr_sprite_mirror_inc, sprites.vhd;
		nx.spr_nr_slot = (uint8_t) (((nx.spr_nr_slot + 1) & 0x7F) | (nx.spr_pat_msb << 7));	// jnext's
		if (nx.nr[0x09] & 0x10) SprTieFromNr ();			// sprites.cpp), not port 0x57's rule
		break;
	case 0x40: nx.pal_index = v; nx.pal_9first = false;				break;
	case 0x41: nx.pal_9first = false; PalWrite (Rgb8To333 (v), 0);			break;
	case 0x43:
		nx.pal_target = (v >> 4) & 7; nx.pal_no_inc = v & 0x80;
		nx.pal_second[NX_PAL_SPR] = v & 8; nx.pal_second[NX_PAL_L2] = v & 4; nx.pal_second[NX_PAL_ULA] = v & 2;
		break;
	case 0x44:
		if (!nx.pal_9first)
		{
			nx.pal_9byte = v;
			nx.pal_9first = true;
		}
		else
		{
			const uint8_t f = nx.pal_9byte;
			nx.pal_9first = false;
			PalWrite ((uint16_t) ((((f >> 5) & 7) << 6) | (((f >> 2) & 7) << 3) | ((f & 3) << 1) | (v & 1)),
				  (v >> 6) & 3);
		}
		break;
	case 0x4A: nx.fallback = v;							break;
	case 0x8C: MapSlots ();								break;	// the alternate ROM
	case 0x8E:								// mmu.cpp's write_nr_8e
	{
		if (v & 0x08)
		{
			nx.port_7ffd = (uint8_t) ((nx.port_7ffd & ~7) | ((v >> 4) & 7));
			nx.port_dffd = (uint8_t) ((nx.port_dffd & ~0x0F) | (v >> 7));
		}
		if (!(v & 0x04))
		{
			nx.port_7ffd = (uint8_t) ((nx.port_7ffd & ~0x10) | ((v & 1) << 4));
		}
		nx.port_1ffd = (uint8_t) ((nx.port_1ffd & ~7) | ((v & 2) << 1) | (v & 1) << 1 | ((v >> 2) & 1));
		const bool special = nx.port_1ffd & 1;
		Paging (!(special || nx.p3_special_old || (v & 0x08)));
		break;
	}
	case 0x4B: nx.spr_transp = v;							break;
	case 0x4C: nx.tm_transp = v & 0x0F;						break;
	case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
		nx.slot_page[r - 0x50] = v;
		MapSlots ();
		break;
	case 0x60:								// copper.cpp's write_reg_0x60
	{
		const unsigned w = (nx.cu_waddr >> 1) & 0x3FF;
		const uint8_t was = CuClass (nx.copper[w]);
		if (!(nx.cu_waddr & 1))
		{
			nx.cu_stored = v;
			nx.copper[w] = (uint16_t) ((nx.copper[w] & 0x00FF) | (v << 8));
		}
		else
		{
			nx.copper[w] = (uint16_t) ((nx.copper[w] & 0xFF00) | v);
		}
		if (CuClass (nx.copper[w]) != was) nx_copper_changed ();
		nx.cu_waddr = (nx.cu_waddr + 1) & 0x7FF;
		break;
	}
	case 0x61: nx.cu_waddr = (uint16_t) ((nx.cu_waddr & 0x700) | v);		break;
	case 0x62:
		nx.cu_mode = (v >> 6) & 3;
		nx.cu_waddr = (uint16_t) ((nx.cu_waddr & 0x0FF) | ((v & 7) << 8));
		break;
	case 0x63:
	{
		const unsigned w = (nx.cu_waddr >> 1) & 0x3FF;
		if (!(nx.cu_waddr & 1)) nx.cu_stored = v;
		else
		{
			const uint8_t was = CuClass (nx.copper[w]);
			nx.copper[w] = (uint16_t) ((nx.cu_stored << 8) | v);
			if (CuClass (nx.copper[w]) != was) nx_copper_changed ();
		}
		nx.cu_waddr = (nx.cu_waddr + 1) & 0x7FF;
		break;
	}
	case 0x68: nx.ula_on = !(v & 0x80); nx.blend = (v >> 5) & 3; nx.stencil = v & 1;	break;
	case 0x69: nx.l2_on = v & 0x80; nx.ula_bank7 = v & 0x40; nx.port_ff = (uint8_t) ((nx.port_ff & 0xC0) | (v & 0x3F));
		   nx_l2_wr_flags ();										break;
	case 0x6B:
		nx.tm_on = v & 0x80; nx.tm_80col = v & 0x40; nx.tm_force_attr = v & 0x20;
		nx.pal_second[NX_PAL_TM] = v & 0x10; nx.tm_text = v & 8; nx.tm_512 = v & 2; nx.tm_over_ula = v & 1;
		TmWrFlags ();
		break;
	case 0x6C: nx.tm_default_attr = v;						break;
	case 0x6E: nx.tm_map_base = TmBase (v);						break;
	case 0x6F: nx.tm_def_base = TmBase (v);						break;
	case 0x70: nx.l2_res = (v >> 4) & 3; nx.l2_pal_off = v & 0x0F; nx_l2_wr_flags ();	break;
	case 0x71: nx_l2_reg_write (now); nx.l2_sx = (uint16_t) ((nx.l2_sx & 0xFF) | ((v & 1) << 8));	break;
	default:									break;
	}
}

static uint32_t s_ReadMc;			// the master cycle of the port read in progress (NR 0x1E, 0x1F)

uint8_t nx_nextreg_read (uint8_t r)
{
	switch (r)
	{
	// RaspMetal: the machine ID 0x08, an emulator's, in configuration mode, so
	// TBBLUE.FW shows its TBBlue screen and no Sinclair logo (SpecNext's CONTRIBUTING.md §13 asks emulators for the
	// TBBlue logo at boot); the Next's 0x0A from the firmware's handover, which NextZXOS needs. jnext reads 0x0A always
	case 0x00: return nx.config_mode ? 0x08 : nx.nr[0x00];
	case 0x02: return (uint8_t) ((nx.reset_type & 3) | (nx.nmi_pend_mf ? 0x08 : 0) | (nx.nmi_pend_dm ? 0x04 : 0));
	case 0x03: return (uint8_t) (((nx.timing_next + 1) << 4) | (nx.dt_lock ? 0x08 : 0) | nx.nr03_type);
	case 0x04: return 0;
	case 0x81: return (uint8_t) (0x80 | (nx.nr[0x81] & 0x78));	// the bus's ROMCS idle; bits 2-0 0 (zxnext.vhd, jnext's)
	case 0x85: return nx.nr[0x85] & 0x8F;				// bits 6-4 0 (zxnext.vhd 6138)
	case 0xA2: return (uint8_t) ((nx.nr[0xA2] & 0xDD) | 0x02);	// bit 5 0, bit 1 1 (the Pi's I2S control)
	case 0x07:							// the speed, actual (bits 5:4) and asked (1:0)
	{
		const unsigned actual = nx.div == 8 ? 0 : nx.div == 4 ? 1 : nx.div == 2 ? 2 : 3;
		return (uint8_t) ((actual << 4) | (nx.nr[0x07] & 3));
	}
	case 0x08: return (uint8_t) ((nx.port_7ffd & 0x20 ? 0 : 0x80) | (nx.nr[0x08] & 0x7F));	// bit 7: paging unlocked
	case 0x12: return nx.l2_bank;
	case 0x13: return nx.l2_shadow;
	case 0x18: case 0x19: case 0x1A: case 0x1B:			// a clip window's value at its index
	{
		const nx_clip_t *const Clip[4] = {&nx.l2_clip, &nx.spr_clip, &nx.ula_clip, &nx.tm_clip};
		const nx_clip_t *c = Clip[r - 0x18];
		const unsigned i = nx.clip_idx[r - 0x18] & 3;
		return (uint8_t) (i == 0 ? c->x1 : i == 1 ? c->x2 : i == 2 ? c->y1 : c->y2);
	}
	case 0x1C: return (uint8_t) ((nx.clip_idx[3] << 6) | (nx.clip_idx[2] << 4) | (nx.clip_idx[1] << 2) | nx.clip_idx[0]);
	case 0x28: return nx.pal_9byte;
	case 0xC0: return (uint8_t) ((nx.im2_c0 & 0xE9) | (CpuIm () << 1));
	case 0xC4: return (uint8_t) ((nx.c4_expbus ? 0x80 : 0) | (nx.line_int_on ? 2 : 0) | (nx.ula_int_off ? 0 : 1));
	case 0xC6: return nx.nr[0xC6] & 0x77;
	case 0xC5: return nx_ctc_int_en ();
	case 0xC8: return nx.im2_status;
	case 0xC9: return nx.im2_ctc_status;
	case 0xCC: return (uint8_t) (nx.nr[0xCC] & 0x83);
	case 0xCE: return (uint8_t) (nx.nr[0xCE] & 0x77);
	case 0xCA:							// the UARTs' status or request (zxnext.vhd 6253-6254)
	{
		UartTo (s_ReadMc);
		const uint8_t st = (uint8_t) (nx.im2_uart_status | (nx.im2_dev[NX_IM2_U0RX] == 1 ? 1 : 0)
					      | (nx.im2_dev[NX_IM2_U1RX] == 1 ? 2 : 0) | (nx.im2_dev[NX_IM2_U0TX] == 1 ? 4 : 0)
					      | (nx.im2_dev[NX_IM2_U1TX] == 1 ? 8 : 0));
		return (uint8_t) (((st & 8) ? 0x40 : 0) | ((st & 2) ? 0x30 : 0) | ((st & 4) ? 0x04 : 0) | ((st & 1) ? 0x03 : 0));
	}
	case 0x34: return nx.spr_nr_slot & 0x7F;
	case 0x69: return (uint8_t) ((nx.l2_on ? 0x80 : 0) | (nx.ula_bank7 ? 0x40 : 0) | (nx.port_ff & 0x3F));
	case 0x6E: case 0x6F: return nx.nr[r] & 0xBF;
	case 0x8E:							// the legacy paging as NR 0x8E writes it (mmu.cpp's read_nr_8e)
		return (uint8_t) (((nx.port_dffd & 1) << 7) | ((nx.port_7ffd & 7) << 4) | 0x08 | ((nx.port_1ffd & 1) << 2)
				  | ((nx.port_1ffd >> 1) & 2)
				  | ((nx.port_1ffd & 1) ? (nx.port_1ffd >> 1) & 1 : (nx.port_7ffd >> 4) & 1));
	case 0x40: return nx.pal_index;
	case 0x41:							// the entry at the index: RRRGGGBB (palette.cpp's read_8bit)
	case 0x44:							// its priority and blue's low bit (read_9bit)
	{
		static const int Kind[4] = {NX_PAL_ULA, NX_PAL_L2, NX_PAL_SPR, NX_PAL_TM};
		const int bank = nx.pal_target >= 4, kind = Kind[nx.pal_target & 3];
		const uint16_t rgb = nx.pal[kind][bank][nx.pal_index];
		if (r == 0x41) return (uint8_t) (rgb >> 1);
		return (uint8_t) (((nx.pal_prio[kind][bank][nx.pal_index] & 3) << 6) | (rgb & 1));
	}
	case 0x1E: return (uint8_t) ((Cvc (s_ReadMc, 0) >> 8) & 1);
	case 0x1F: return (uint8_t) Cvc (s_ReadMc, 0);
	case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
		return nx.slot_page[r - 0x50];
	case 0x61: return (uint8_t) nx.cu_waddr;
	case 0x62: return (uint8_t) ((nx.cu_mode << 6) | ((nx.cu_waddr >> 8) & 7));
	case 0xB0: return KeysLive () ? nx.ext_keys[0] : nx.ext_keys_seen[0];
	case 0xB1: return KeysLive () ? nx.ext_keys[1] : nx.ext_keys_seen[1];
	case 0xB2: return (uint8_t) ((((nx.joy[1] >> 10) & 1) << 7) | (((nx.joy[1] >> 9) & 1) << 6) | (((nx.joy[1] >> 8) & 1) << 5)
				     | (((nx.joy[1] >> 11) & 1) << 4) | (((nx.joy[0] >> 10) & 1) << 3) | (((nx.joy[0] >> 9) & 1) << 2)
				     | (((nx.joy[0] >> 8) & 1) << 1) | ((nx.joy[0] >> 11) & 1));	// X Z Y Mode, right then left
	default:   return nx.nr[r];
	}
}

// ---- DMA (port 0x6B): zxnDMA's registers as programs set them (jnext's peripheral/dma.cpp), its transfers in the
// CPU's slots as jnext steps them (DmaSlot)

enum { DMA_A_LO = 1, DMA_A_HI, DMA_LEN_LO, DMA_LEN_HI, DMA_A_TIMING, DMA_B_TIMING, DMA_B_PRESCALER, DMA_B_LO, DMA_B_HI,
       DMA_SKIP, DMA_RD_MASK };

static void DmaReadNext (int after)			// the read sequence's next field in the mask (dma.cpp's advance_read_seq)
{
	for (int i = 1; i <= 7; i++)
	{
		const int bit = (after + i) % 7;
		if (nx.dma.rd_mask & (1 << bit))
		{
			nx.dma.rd_seq = (uint8_t) bit;
			return;
		}
	}
	nx.dma.rd_seq = 0;
}

static uint8_t DmaRead (void)				// port 0x6B read: the sequence's field (dma.cpp's read)
{
	const uint16_t src = nx.dma.a_to_b ? nx.dma.ca : nx.dma.cb, dst = nx.dma.a_to_b ? nx.dma.cb : nx.dma.ca;
	const uint16_t pa = nx.dma.a_to_b ? src : dst, pb = nx.dma.a_to_b ? dst : src;
	uint8_t v;
	switch (nx.dma.rd_seq)
	{
	case 0:  v = (uint8_t) ((nx.dma.eob ? 0x00 : 0x20) | 0x1A | (nx.dma.one ? 1 : 0)); break;	// 00E1101T
	case 1:  v = (uint8_t) nx.dma.count;		break;
	case 2:  v = (uint8_t) (nx.dma.count >> 8);	break;
	case 3:  v = (uint8_t) pa;			break;
	case 4:  v = (uint8_t) (pa >> 8);		break;
	case 5:  v = (uint8_t) pb;			break;
	default: v = (uint8_t) (pb >> 8);		break;
	}
	DmaReadNext (nx.dma.rd_seq);
	return v;
}

// The time of a byte (jnext 1.5.21's dma.cpp, GH #633; formerly a flat 2 T-states, jnext 1.5.1's
// CHARGED_TSTATES_PER_BYTE): the source port's read cycles, then the destination's write cycles, as WR1's and WR2's
// timing bytes set them (dma.vhd:313-316, :365-368: 00 → 4, 01 → 3, 10 → 2, 11 → 4; 3 + 3 after a reset), plus the
// 28 MHz wait of a memory read on a 2-cycle read only (dma.vhd:140-145: only READ_4 right after READ_1 sees the
// pulse). Not modelled: the ULA's contention of the DMA's cycles at 3.5 MHz (GH #634) and the SPI master's wait on
// port 0xEB (GH #635).
static void DmaFinish (void)				// the block's end (dma.vhd's FINISH_DMA): again, or idle
{
	nx.dma.eob = true;
	if (nx.dma.restart)
	{
		nx.dma.ca = nx.dma.a;
		nx.dma.cb = nx.dma.b;
		nx.dma.count = nx.dma.zilog ? 0xFFFF : 0;	// jnext's cmd_load: the Z80-DMA's -1
		nx.dma.start = true;			// the bus asked for again (dma.vhd:473-488)
	}
	else
	{
		nx.dma.active = false;
		nx.dma.one = false;
	}
}

static bool DmaCpu (void)				// the slot is the CPU's: the delay refreshed after it
{
	nx.dma.cpu = true;
	return false;
}

static bool DmaHeld (void)				// no byte this slot: the CPU waits while the bus is held (not
{							// burst mode), a T-state at a time (emulator.cpp's minimum advance)
	if (nx.dma.mode == 2 || !nx.dma.active) return DmaCpu ();
	const uint32_t to = nx.dma.waiting && nx.dma.gate > nx.mc ? nx.dma.gate - nx.mc : 1;
	nx.mc += (to + nx.div - 1) / nx.div * nx.div;
	return true;
}

static uint16_t DmaDelayEn (void);
static bool DmaDelayNow (void);

// One slot of the DMA's, before an instruction would start (emulator.cpp's step: execute_burst (16); a byte charged
// its programmed read and write cycles, above DmaFinish). Up to 16 bytes, or 1
// in burst mode; with a prescaler one, then a wait until 32 x the prescaler master cycles from its start (875 kHz /
// the prescaler), in which burst mode gives the bus back to the CPU. True when the slot was the DMA's (the CPU
// waits), false when the CPU runs it.
// The IM2 controller's delay (NR 0xCC-0xCE, zxnext.vhd:2001-2010, as jnext's emulator.cpp step and dma.cpp's
// tick_arbitration): the bus is asked for (START_DMA: at ENABLE, an auto-restart, a burst's wait over) only while no
// delaying device requests or is in service; held back, the CPU runs, bus free in any mode. jnext's latch moves after
// instructions only (its IM2 controller ticks after them), not in the DMA's slots; a burst's wait that ends in an
// instruction asks for the bus with the latch from before it (tick_burst_wait), then again after it (START_DMA)
static bool DmaSlot (void)
{
	if (nx.dma.cpu)					// the delay as the last instruction ended
	{
		nx.dma.cpu = false;
		nx.dma.delay_prev = nx.dma.delay;
		nx.dma.delay = DmaDelayNow ();
	}
	if (nx.dma.waiting)
	{
		if (nx.mc < nx.dma.gate) return DmaHeld ();
		nx.dma.waiting = false;
		if (nx.dma.count >= nx.dma.len)		// the last byte's wait over: the block's end
		{
			DmaFinish ();
			return DmaHeld ();
		}
		if (nx.dma.mode == 2) nx.dma.start = nx.dma.delay_prev;	// burst: the bus asked for again as the wait
	}								// ended, granted unless the latch then held it
	if (nx.dma.start)
	{
		if (nx.dma.delay) return DmaCpu ();	// held back: the CPU runs
		nx.dma.start = false;
	}
	const uint32_t t0 = nx.mc;
	const bool src_io = nx.dma.a_to_b ? nx.dma.a_io : nx.dma.b_io, dst_io = nx.dma.a_to_b ? nx.dma.b_io : nx.dma.a_io;
	const uint8_t src_mode = nx.dma.a_to_b ? nx.dma.a_mode : nx.dma.b_mode;
	const uint8_t dst_mode = nx.dma.a_to_b ? nx.dma.b_mode : nx.dma.a_mode;
	static const uint8_t cycles[4] = { 4, 3, 2, 4 };	// a timing byte's cycles (dma.vhd's READ_n, WRITE_n)
	const unsigned rc = cycles[(nx.dma.a_to_b ? nx.dma.a_timing : nx.dma.b_timing) & 3];
	const unsigned wc = cycles[(nx.dma.a_to_b ? nx.dma.b_timing : nx.dma.a_timing) & 3];
	unsigned n = 0, waits = 0;
	nx_dac_src = 1;
	while (n < 16 && nx.dma.active)
	{
		uint16_t *const ps = nx.dma.a_to_b ? &nx.dma.ca : &nx.dma.cb, *const pd = nx.dma.a_to_b ? &nx.dma.cb : &nx.dma.ca;
		const uint16_t src = *ps, dst = *pd;
		if (!src_io && rc == 2) waits += nx.rwait[src >> 13];	// the 28 MHz wait: a 2-cycle read only
		const uint8_t v = src_io ? nx_in (src, t0)
					 : (*nx.lto[src >> 13] = nx.lrd[src >> 13][src & nx.lmask[src >> 13]]);	// the SRAM latch's
		if (dst_io) nx_out (dst, v, t0);
		else
		{
			uint8_t *const p = &nx.wr[dst >> 13][dst & 0x1FFF];
			if (nx.ula_wr[dst >> 13] && (dst & 0x1FFF) < 0x1B00) nx_ula_write (p, *p, t0);	// a screen's bytes
			if (nx.l2_wr[dst >> 13]) nx_l2_write (p, *p, t0);				// Layer 2's
			if (nx.tm_wr[dst >> 13]) nx_tm_write (p, *p, t0);				// the tilemap's
			*p = v;
		}
		*ps = (uint16_t) (src + (src_mode == 1 ? 1 : src_mode == 0 ? -1 : 0));
		*pd = (uint16_t) (dst + (dst_mode == 1 ? 1 : dst_mode == 0 ? -1 : 0));
		n++;
		nx.dma.count++;
		nx.dma.one = true;
		nx.dma.transferred++;
		if (nx.dma.presc != 0)				// its wait, from this byte's start (dma.vhd:309, :424)
		{
			nx.dma.waiting = true;
			nx.dma.gate = t0 + 32u * nx.dma.presc;
			break;
		}
		if (nx.dma.count >= nx.dma.len)
		{
			DmaFinish ();
			break;
		}
		if (nx.dma.delay)				// dma.vhd:427-431: the bus given back mid-block (as
		{						// jnext: its latch can't rise while the DMA holds the bus)
			nx.dma.start = true;
			break;
		}
		if (nx.dma.mode == 2) break;			// burst: a byte a slot
	}
	nx_dac_src = 0;
	nx.mc += (n * (rc + wc) + waits) * nx.div;
	return true;
}

static void DmaEnable (void)				// ENABLE, or WR3's enable (dma.vhd:578-580, :724-725): from
{							// the next slot, asking for the bus
	nx.dma.active = true;
	nx.dma.waiting = false;
	nx.dma.start = true;
	nx.dma.cpu = true;				// this instruction's end: the delay refreshed
	nx_cpu_break = 1;
}

static void DmaWrite (uint8_t v, bool zilog)	// RaspMetal: zilog through port 0x0B (jnext's z80_compat)
{
	nx.dma.zilog = zilog;
	if (nx.dma.wr_n > 0)						// a register's following bytes
	{
		const uint8_t what = nx.dma.wr_next[0];
		memmove (nx.dma.wr_next, nx.dma.wr_next + 1, sizeof nx.dma.wr_next - 1);
		nx.dma.wr_n--;
		switch (what)
		{
		case DMA_A_LO:	nx.dma.a = (uint16_t) ((nx.dma.a & 0xFF00) | v);	break;
		case DMA_A_HI:	nx.dma.a = (uint16_t) ((nx.dma.a & 0x00FF) | (v << 8));	break;
		case DMA_LEN_LO: nx.dma.len = (uint16_t) ((nx.dma.len & 0xFF00) | v);	break;
		case DMA_LEN_HI: nx.dma.len = (uint16_t) ((nx.dma.len & 0x00FF) | (v << 8)); break;
		case DMA_A_TIMING:
			nx.dma.a_timing = v & 3;
			if (v & 0x20)			// port A's prescaler byte follows: not used (dma.cpp)
			{
				memmove (nx.dma.wr_next + 1, nx.dma.wr_next, sizeof nx.dma.wr_next - 1);
				nx.dma.wr_next[0] = DMA_SKIP;
				nx.dma.wr_n++;
			}
			break;
		case DMA_B_TIMING:
			nx.dma.b_timing = v & 3;
			if (v & 0x20)			// a prescaler byte follows, first
			{
				memmove (nx.dma.wr_next + 1, nx.dma.wr_next, sizeof nx.dma.wr_next - 1);
				nx.dma.wr_next[0] = DMA_B_PRESCALER;
				nx.dma.wr_n++;
			}
			break;
		case DMA_B_LO:	nx.dma.b = (uint16_t) ((nx.dma.b & 0xFF00) | v);	break;
		case DMA_B_HI:	nx.dma.b = (uint16_t) ((nx.dma.b & 0x00FF) | (v << 8));	break;
		case DMA_RD_MASK: nx.dma.rd_mask = v; DmaReadNext (-1);			break;
		case DMA_B_PRESCALER: nx.dma.presc = v;					break;
		default:								break;
		}
		return;
	}
	uint8_t n = 0;
#define DMA_NEXT(x) (nx.dma.wr_next[n++] = (x))
	if (!(v & 0x80))
	{
		if (v & 3)							// WR0
		{
			nx.dma.a_to_b = v & 4;
			if (v & 0x08) DMA_NEXT (DMA_A_LO);
			if (v & 0x10) DMA_NEXT (DMA_A_HI);
			if (v & 0x20) DMA_NEXT (DMA_LEN_LO);
			if (v & 0x40) DMA_NEXT (DMA_LEN_HI);
		}
		else if ((v & 7) == 4)						// WR1: port A
		{
			nx.dma.a_io = v & 8;
			nx.dma.a_mode = (v >> 4) & 3;
			if (v & 0x40) DMA_NEXT (DMA_A_TIMING);
		}
		else if ((v & 7) == 0)						// WR2: port B
		{
			nx.dma.b_io = v & 8;
			nx.dma.b_mode = (v >> 4) & 3;
			if (v & 0x40) DMA_NEXT (DMA_B_TIMING);
		}
	}
	else
	{
		switch (v & 3)
		{
		case 0:								// WR3
			if (v & 0x08) DMA_NEXT (DMA_SKIP);
			if (v & 0x10) DMA_NEXT (DMA_SKIP);
			if (v & 0x40) DmaEnable ();				// its DMA enable, as ENABLE
			break;
		case 1:								// WR4
			nx.dma.mode = (v >> 5) & 3;
			if (v & 0x04) DMA_NEXT (DMA_B_LO);
			if (v & 0x08) DMA_NEXT (DMA_B_HI);
			if (v & 0x10) DMA_NEXT (DMA_SKIP);
			break;
		case 2:								// WR5: auto-restart
			if ((v & 0xC7) == 0x82) nx.dma.restart = v & 0x20;
			break;
		default:							// WR6: commands
			if (v == 0xCF)		{ nx.dma.ca = nx.dma.a; nx.dma.cb = nx.dma.b; nx.dma.eob = false;		// LOAD
						  nx.dma.count = zilog ? 0xFFFF : 0; }	// (the Z80-DMA's -1: jnext's)
			else if (v == 0xD3)	{ nx.dma.eob = false; nx.dma.count = zilog ? 0xFFFF : 0; }	// CONTINUE
			else if (v == 0x87)	DmaEnable ();				// ENABLE
			else if (v == 0x83)	{ nx.dma.active = nx.dma.waiting = false; nx.dma.one = false; }	// DISABLE
			else if (v == 0xC3)						// RESET
			{
				nx.dma.active = nx.dma.waiting = nx.dma.restart = false;
				nx.dma.eob = nx.dma.one = false;
				nx.dma.a_timing = nx.dma.b_timing = 1;
				nx.dma.presc = 0;
			}
			else if (v == 0xBB)	DMA_NEXT (DMA_RD_MASK);				// the read mask follows
			else if (v == 0xBF)	nx.dma.rd_seq = 0;				// read the status
			else if (v == 0x8B)	nx.dma.eob = nx.dma.one = false;		// the status again
			else if (v == 0xA7)	DmaReadNext (-1);				// the read sequence
			break;
		}
	}
	nx.dma.wr_n = n;
#undef DMA_NEXT
}

// ---- ports (emulator.cpp's port handlers)

// The joysticks (zxnext.vhd:3429-3506, membrane_stick.vhd:117-198; jnext's joystick.cpp and membrane_stick.cpp):
// NR 0x05's mode for each connector (bits 3, 7:6 the left's, 1, 5:4 the right's): 0 Sinclair 2, 1 Kempston 1,
// 2 cursor, 3 Sinclair 1, 4 Kempston 2, 5 Mega Drive 1, 6 Mega Drive 2, 7 user-defined keys. Kempston modes give
// port 0x1F or 0x37 the lines 5:0 (right, left, down, up, B, C), the Mega Drive modes 7:0 (A and Start too); both
// connectors OR into a port; a port no connector feeds, or its NR 0x82 bit off, reads 0xFF. The keyboard modes press
// keys (ANDed into the rows read): each line's key from the keymap, Sinclair 2's cells 5-9, cursor's 10-14,
// Sinclair 1's 0-4, user-defined's 16-27 (12 lines), the right connector's 32 further. NR 0xB2 reads X, Y, Z and Mode
// in every mode
static const uint8_t JoyKeymap[64] = {			// keyjoy_64_6.coe (jnext's k_default_keymap)
	0x23, 0x24, 0x22, 0x21, 0x20, 0x19, 0x18, 0x1A, 0x1B, 0x1C, 0x22, 0x1C, 0x24, 0x23, 0x20, 0x3F,
	0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07,
	0x23, 0x24, 0x22, 0x21, 0x20, 0x19, 0x18, 0x1A, 0x1B, 0x1C, 0x22, 0x1C, 0x24, 0x23, 0x20, 0x3F,
	0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07};

void nx_joy_keymap_reset (void)
{
	memcpy (nx.joy_keymap, JoyKeymap, sizeof nx.joy_keymap);
	nx.joy_km_sel = 0;
	nx.joy_km_addr = 0;
}

static unsigned JoyMode (int c)
{
	const uint8_t v = nx.nr[0x05];
	return c == 0 ? (((v >> 3) & 1) << 2) | ((v >> 6) & 3) : (((v >> 1) & 1) << 2) | ((v >> 4) & 3);
}

static uint8_t JoyPort (int p)				// port 0x1F (0) or 0x37 (1)
{
	if (!(nx.nr[0x82] & (p == 0 ? 0x40 : 0x80))) return 0xFF;
	const unsigned kemp = p == 0 ? 1 : 4, md = p == 0 ? 5 : 6;
	bool fed = false;
	uint8_t v = 0;
	for (int c = 0; c < 2; c++)
	{
		const unsigned m = JoyMode (c);
		if (m != kemp && m != md) continue;
		fed = true;
		v |= (uint8_t) (nx.joy[c] & (m == md ? 0xFF : 0x3F));
	}
	return fed ? v : 0xFF;
}

static uint8_t JoyFold (int row, uint8_t keys)		// a keyboard row with the joysticks' keys pressed
{
	static const int8_t First[8] = {5, -1, 10, 0, -1, -1, -1, 16};	// each mode's first cell (the left's)
	for (int c = 0; c < 2; c++)
	{
		const unsigned m = JoyMode (c);
		if (First[m] < 0 || nx.joy[c] == 0) continue;
		const int base = First[m] + 32 * c, lines = m == 7 ? 12 : 5;
		for (int b = 0; b < lines; b++)
		{
			if (!(nx.joy[c] & (1u << b))) continue;
			const uint8_t cell = nx.joy_keymap[base + b];
			if ((cell & 7) <= 4 && ((cell >> 3) & 7) == row) keys &= (uint8_t) ~(1u << (cell & 7));
		}
	}
	return keys;
}

static uint8_t AyRead (bool reg_mode)			// the selected AY read (turbosound.cpp's reg_read, ay_chip.cpp's
{							// read_data, ym2149.vhd:240-249)
	const unsigned c = nx.ay_chip % 3, addr = nx.ay_sel[c] & 0x1F, r = addr & 0x0F;
	const bool ay = nx.nr[0x06] & 1;			// AY mode (NR 0x06 bit 0), else YM
	if (reg_mode) return (uint8_t) (((3 - c) << 6) | addr);	// its ID (3, 2, 1) and the address
	if ((addr & 0x10) && !ay) return 0xFF;
	const uint8_t *g = nx.ay[c];
	if (r == 14) return (g[7] & 0x40) ? g[14] : 0xFF;	// the I/O ports: an input's pins, tied high
	if (r == 15) return (g[7] & 0x80) ? g[15] : 0xFF;
	if (ay && (r == 1 || r == 3 || r == 5 || r == 13)) return g[r] & 0x0F;	// AY mode: the unused bits
	if (ay && (r == 6 || r == 8 || r == 9 || r == 10)) return g[r] & 0x1F;
	return g[r];
}

uint8_t nx_in (uint16_t port, uint32_t mc)
{
	if (!(port & 1))						// the ULA, at any even port (zxnext.vhd:2582)
	{
		uint8_t v = 0x1F;
		const uint8_t *const keys = KeysLive () ? nx.keys : nx.keys_seen;
		for (int row = 0; row < 8; row++)
		{
			if (!(port & (0x100 << row))) v &= JoyFold (row, keys[row]);
		}
		// bit 6, EAR: with no tape the input relaxes to 0, or to MIC with NR 0x08's issue 2 keyboard, ORed with
		// the last OUT's EAR (zxnext.vhd:3459, :1636; jnext's audio_ear_in): an idle Next reads 0xBF
		const bool ear = ((nx.nr[0x08] & 1) && (nx.port_fe & 0x08)) || (nx.port_fe & 0x10);
		return (uint8_t) (0xA0 | (ear ? 0x40 : 0) | v);
	}
	const int mf = MfPort (port, false);			// the Multiface's ports, beside the others' (its readback first)
	if (mf >= 0) return (uint8_t) mf;
	switch (port & 0xFF)
	{
	case 0x1F: return JoyPort (0);					// Kempston 1, Mega Drive 1 (NR 0x82 bit 6)
	case 0x37: return JoyPort (1);					// Kempston 2, Mega Drive 2 (NR 0x82 bit 7)
	case 0xEB: return (nx.nr[0x83] & 0x08) ? nx_spi_read () : 0xFF;		// the SD card's SPI (0xE7 write-only)
	case 0xE3: return nx.dm_ctl;
	case 0xDF:							// the Kempston mouse (mouse.cpp, zxnext.vhd:3546-3560)
		switch (port >> 8)
		{
		case 0xFA: return (uint8_t) (((nx.mouse_wheel & 15) << 4) | 0x08 | (~nx.mouse_buttons & 7));
		case 0xFB: return nx.mouse_x;
		case 0xFF: return nx.mouse_y;
		default:   return 0xFF;
		}
	case 0x3B:
		if ((port >> 8) == 0x25) { s_ReadMc = mc; return nx_nextreg_read (nx.nr_sel); }
		if ((port >> 8) == 0x24) return nx.nr_sel;
		if ((port >> 8) == 0x12)					// Layer 2's port (zxnext.vhd:3933, jnext's readback):
			return (uint8_t) ((nx.port_123b & 0xCD) | (nx.l2_on ? 2 : 0));	// the offset not; bit 1 as NR 0x69
		if ((port >> 8) == 0x10 || (port >> 8) == 0x11)		// I2C: the RTC (gated as jnext's)
			return (nx.nr[0x83] & 0x04) ? nx_i2c_read ((port >> 8) == 0x11) : 0xFF;
		if ((port >> 8) >= 0x13 && (port >> 8) <= 0x16)		// the UARTs (NR 0x83 bit 4; 0x133B status, 0x143B RX,
			return (nx.nr[0x83] & 0x10) ? UartRead ((port >> 8) & 3, mc) : 0xFF;	// 0x153B select, 0x163B frame)
		if ((port >> 8) >= 0x18 && (port >> 8) <= 0x1F)		// the CTC (NR 0x85 bit 3); 0x1C3B-0x1F3B read 0
			return !(nx.nr[0x85] & 0x08) ? 0xFF : (port >> 8) <= 0x1B ? nx_ctc_read ((port >> 8) & 3, mc) : 0x00;
		return 0x00;
	case 0x6B: return DmaRead ();
	case 0x0B: return (nx.nr[0x85] & 0x02) ? DmaRead () : 0xFF;	// RaspMetal (TX-1696): the Z80-DMA's port
									// (NR 0x85 bit 1, jnext's port_dma_0b_io_en)
	case 0xFD:							// 0xFFFD; 0xBFFD on the +3's timing only
		if ((port & 0xF000) == 0xD000 || !(nx.nr[0x84] & 1)) return 0xFF;	// (NR 0x84 bit 0 the AYs' ports)
		if ((port & 0xC000) == 0xC000 || ((port & 0xC000) == 0x8000 && nx.timing == NX_TIMING_PLUS3)) return AyRead (false);
		return 0xFF;
	case 0xF5:							// 0xBFF5: the chip's ID and the address
		if ((port & 0xC000) == 0x8000 && (nx.nr[0x84] & 1)) return AyRead (true);
		return 0xFF;
	case 0xFF:							// Timex's register read back with NR 0x08 bit 2 and
		if ((nx.nr[0x08] & 0x04) && (nx.nr[0x82] & 0x01)) return nx.port_ff;	// NR 0x82 bit 0
		return 0xFF;						// (zxnext.vhd:2813); not yet the 48K/128K floating bus
	default:
		return 0xFF;
	}
}

// The DACs' ports (emulator.cpp's handlers): NR 0x84's families (bit 1 SoundDrive 1, 2 SoundDrive 2, 3 Profi, 4
// Covox, 5 Covox mono, 6 GS Covox, 7 Specdrum), all off with NR 0x08 bit 3
static void DacPort (uint8_t lo, uint8_t v, uint32_t mc)
{
	const uint8_t e = nx.nr[0x84];
	if (!(nx.nr[0x08] & 0x08)) return;
	switch (lo)
	{
	case 0x1F: if (e & 0x02) nx_sound_dac (0, v, mc);						break;
	case 0x0F: if (e & 0x12) nx_sound_dac (1, v, mc);						break;
	case 0x4F: if (e & 0x12) nx_sound_dac (2, v, mc);						break;
	case 0x5F: if (e & 0x0A) nx_sound_dac (3, v, mc);						break;
	case 0x3F: if (e & 0x08) nx_sound_dac (0, v, mc);						break;
	case 0xF1: if (e & 0x04) nx_sound_dac (0, v, mc);						break;
	case 0xF3: if (e & 0x04) nx_sound_dac (1, v, mc);						break;
	case 0xF9: if (e & 0x04) nx_sound_dac (2, v, mc);						break;
	case 0xFB:
		if (e & 0x04) nx_sound_dac (3, v, mc);
		else if (e & 0x20) { nx_sound_dac (3, v, mc); nx_sound_dac (0, v, mc); }
		break;
	case 0xB3: if (e & 0x40) { nx_sound_dac (1, v, mc); nx_sound_dac (2, v, mc); }		break;
	case 0xDF: if (e & 0x80) { nx_sound_dac (0, v, mc); nx_sound_dac (3, v, mc); }		break;
	default: break;
	}
}

void nx_out (uint16_t port, uint8_t v, uint32_t mc)
{
	if (!(port & 1))						// the ULA, at any even port (zxnext.vhd:2582)
	{
		nx.border = v & 7;
		nx.port_fe = v;
		nx_sound_fe (v, mc);
		return;
	}
	MfPort (port, true);
	switch (port & 0xFF)
	{
	case 0x3B:
		switch (port >> 8)
		{
		case 0x24: nx.nr_sel = v;						break;
		case 0x25:							// the CPU's at its instruction's end, 3 T-states on
			nx_nr_mc = mc + (nx_dac_src == 1 ? 0 : 3 * nx.div);	// (jnext's); the DMA's at its write
			nx_nextreg_write (nx.nr_sel, v);
			break;
		case 0x10:
		case 0x11: if (nx.nr[0x83] & 0x04) nx_i2c_write ((port >> 8) == 0x11, v);	break;
		case 0x13: case 0x14: case 0x15: case 0x16:			// the UARTs (NR 0x83 bit 4), after the strobe's
			if (nx.nr[0x83] & 0x10) UartWrite ((port >> 8) & 3, v, mc + 1);	// CLK_28 edge (jnext's sync)
			break;
		case 0x18: case 0x19: case 0x1A: case 0x1B:			// the CTC's channels (NR 0x85 bit 3)
			if (nx.nr[0x85] & 0x08) nx_ctc_write ((port >> 8) & 3, v, mc + 1);	// on the CLK_28 edge after the strobe's (jnext's sync_for_port_write)
			nx_cpu_break = 1;					// the CTC's next event may be sooner: the stop again
			break;
		case 0x30:
			nx.spr_slot = v & 0x7F;
			nx.spr_byte = 0;
			nx.spr_pat_msb = v >> 7;
			nx.spr_pat_addr = (uint16_t) (((v & 0x3F) << 8) | ((v & 0x80) ? 0x80 : 0));
			SprTieFromPort ();
			break;
		case 0x12:
			if (v & 0x10) nx.l2_map_offset = v & 7;
			else { nx.port_123b = v; nx.l2_on = v & 2; }
			MapSlots ();
			break;
		}
		break;
	case 0x57:
		nx.spr_attr[nx.spr_slot][nx.spr_byte] = v;
		nx.spr_dirty = true;
		nx.spr_byte++;
		if ((nx.spr_byte == 4 && !(nx.spr_attr[nx.spr_slot][3] & 0x40)) || nx.spr_byte == 5)
		{
			nx.spr_byte = 0;
			nx.spr_slot = (nx.spr_slot + 1) & 0x7F;
			SprTieFromPort ();
		}
		break;
	case 0x5B: nx.spr_pat[nx.spr_pat_addr++ & 0x3FFF] = v;				break;
	case 0x6B: DmaWrite (v, false);							break;
	case 0x0B: if (nx.nr[0x85] & 0x02) DmaWrite (v, true);	break;	// RaspMetal (TX-1696): the Z80-DMA's port, the
									// same DMA (jnext's; NR 0x85 bit 1); its sprites came this way
	case 0x1F: case 0x0F: case 0x4F: case 0x5F: case 0x3F: case 0xF1: case 0xF3: case 0xF9: case 0xFB: case 0xB3:
	case 0xDF: DacPort ((uint8_t) port, v, mc);					break;
	case 0xE7: if (nx.nr[0x83] & 0x08) nx_spi_cs (v);				break;
	case 0xEB: if (nx.nr[0x83] & 0x08) nx_spi_write (v);				break;
	case 0xFF: if (nx.nr[0x82] & 0x01) nx.port_ff = v;				break;	// Timex's screen modes
	case 0xE3:								// DivMMC: MAPRAM stays once set
		nx.dm_ctl = (uint8_t) ((v & 0xBF) | ((nx.dm_ctl | v) & 0x40));
		nx.dm_map = (nx.dm_ctl & 0x80) || nx.dm_hold;
		MapSlots ();
		break;
	case 0xFD:								// the FD family, decoded as the Next's ports; 0xDFFD,
	{									// 0x7FFD and 0x1FFD ignored while 0x7FFD's bit 5 locks
		const bool locked = nx.port_7ffd & 0x20;			// paging (zxnext.vhd:3650, 3691, 3718, 3769, as
		if ((port & 0xF000) == 0xD000)					// jnext's mmu.cpp). 0xDFFD (before 0xFFFD's
		{								// wider decode)
			if (locked) break;
			nx.port_dffd = v;
			Paging (false);
		}
		else if ((port & 0xC000) == 0xC000)				// 0xFFFD
		{
			if (nx.nr[0x84] & 1) nx_sound_ay_select (v, mc);	// NR 0x84 bit 0: the AYs' ports
		}
		else if ((port & 0xC000) == 0x8000)				// 0xBFFD
		{
			if (nx.nr[0x84] & 1) nx_sound_ay_write (v, mc);
		}
		else if ((port & 0xC000) == 0x4000)				// 0x7FFD
		{
			if (locked) break;
			nx.port_7ffd = v;
			nx.ula_bank7 = v & 8;
			Paging (false);
		}
		else if ((port & 0xF000) == 0x1000)				// 0x1FFD
		{
			if (locked) break;
			nx.port_1ffd = v;
			Paging (false);
		}
		break;
	}
	default:
		break;
	}
}

// ---- the copper (copper.cpp's execute, stepped as emulator.cpp does, a master cycle at a time; an unmet WAIT skips)

// RaspMetal: instructions that change nothing a program or the picture can see are
// passed in one step, not a master cycle at a time: a NOP (a MOVE to NR 0x00: one cycle), a MOVE to a read-only register
// (two cycles, the write dropped) or to NR 0x7F, the user register (two cycles; only its last value kept). Atic Atac
// loops a list of 778 NOPs and 245 MOVEs to NR 0x7F all frame as its sample clock: 560,000 steps a frame before, about
// 450 now. The table is made again whenever the list changes (NR 0x60, 0x63, a reset, a state's load).
static bool s_CuStale = true;			// the table isn't the list's
static uint8_t s_CuCost[1024];			// a passable instruction's cycles (1 or 2); 0: one that matters
static uint32_t s_CuSum[1025];			// the passable instructions' cycles before an index (those that matter: 0)
static int16_t s_CuNext[1024];			// from an index, the next instruction that matters (round the list); -1 none
static int16_t s_Cu7F[1024];			// the last MOVE to NR 0x7F at or before an index; -1 none

void nx_copper_changed (void)
{
	s_CuStale = true;
}

static void CuTable (void)
{
	s_CuStale = false;
	int last = -1;
	s_CuSum[0] = 0;
	for (int i = 0; i < 1024; i++)
	{
		const uint8_t cls = CuClass (nx.copper[i]);
		const uint8_t cost = cls == 0 ? 0 : cls == 1 ? 1 : 2;
		s_CuCost[i] = cost;
		s_CuSum[i + 1] = s_CuSum[i] + cost;
		if (cls == 3) last = i;
		s_Cu7F[i] = (int16_t) last;
	}
	int next = -1;					// twice from the end: the first pass finds what lies round the list
	for (int pass = 0; pass < 2; pass++)
	{
		for (int i = 1023; i >= 0; i--)
		{
			if (s_CuCost[i] == 0) next = i;
			s_CuNext[i] = (int16_t) next;
		}
	}
}

static inline uint32_t CuCycles (unsigned a, unsigned b)	// the passable instructions from a up to b, round the list
{
	return b >= a ? s_CuSum[b] - s_CuSum[a] : s_CuSum[1024] - s_CuSum[a] + s_CuSum[b];
}

static void Cu7FOver (unsigned x, unsigned y)			// NR 0x7F as the MOVEs from x up to y (y <= 1024) leave it
{
	if (y > x && s_Cu7F[y - 1] >= (int) x) nx.nr[0x7F] = (uint8_t) nx.copper[s_Cu7F[y - 1]];
}

// The copper at a passable instruction (no MOVE pending) passed on for at most room master cycles (room > 0): to the next
// instruction that matters, or partway, a MOVE's second cycle left pending as a step leaves it. Returns the cycles passed
static uint32_t CuPass (uint32_t room)
{
	const unsigned a = nx.cu_pc & 0x3FF;
	const int nxt = s_CuNext[a];
	uint32_t left = room;
	if (nxt >= 0)
	{
		const uint32_t run = CuCycles (a, (unsigned) nxt);
		if (run <= room)
		{
			if ((unsigned) nxt > a) Cu7FOver (a, (unsigned) nxt);
			else { Cu7FOver (a, 1024); Cu7FOver (0, (unsigned) nxt); }
			nx.cu_pc = (uint16_t) nxt;
			return run;
		}
	}
	else if (left >= s_CuSum[1024])			// nothing matters: whole passes round the list
	{
		Cu7FOver (a, 1024);
		Cu7FOver (0, a);
		left %= s_CuSum[1024];
		if (left == 0) return room;
	}
	unsigned i = a;
	for (;;)
	{
		const unsigned hi = nxt >= 0 && (unsigned) nxt > i ? (unsigned) nxt : 1024;	// this stretch's end
		const uint32_t stretch = s_CuSum[hi] - s_CuSum[i];
		if (hi == 1024 && left >= stretch)	// on round the list
		{
			Cu7FOver (i, 1024);
			left -= stretch;
			i = 0;
			continue;
		}
		unsigned lo = i, up = hi;		// the last index t with the cycles from i to it within what is left
		while (lo < up)
		{
			const unsigned m = (lo + up + 1) / 2;
			if (s_CuSum[m] - s_CuSum[i] <= left) lo = m; else up = m - 1;
		}
		const unsigned t = lo;
		left -= s_CuSum[t] - s_CuSum[i];
		Cu7FOver (i, t);
		if (left != 0)				// a MOVE's first cycle: its write, the second cycle pending
		{
			Cu7FOver (t, t + 1);
			nx.cu_move_pending = true;
			nx.cu_pc = (uint16_t) ((t + 1) & 0x3FF);
		}
		else
		{
			nx.cu_pc = (uint16_t) (t & 0x3FF);
		}
		return room;
	}
}

static void CopperRun (uint32_t mc0, uint32_t mc1)
{
	if (nx.cu_mode == 0 && nx.cu_last_mode == 0)
	{
		return;
	}
	for (uint32_t c = mc0; c < mc1; )
	{
		if (nx.cu_last_mode != nx.cu_mode)
		{
			nx.cu_last_mode = nx.cu_mode;
			if (nx.cu_mode == 1 || nx.cu_mode == 3) nx.cu_pc = 0;
			nx.cu_move_pending = false;
			c++;
			continue;
		}
		if (nx.cu_mode == 0)
		{
			return;
		}
		int hc;
		const int cvc = Cvc (c, &hc);
		const int line_mc = (int) ((c + nx.mcpf - nx.hc_ula_zero * 4) % nx.mcpf % nx.mcpl);
		if (nx.cu_mode == 3 && cvc == 0 && line_mc == 0)
		{
			nx.cu_pc = 0;
			nx.cu_move_pending = false;
			c++;
			continue;
		}
		if (nx.cu_move_pending)
		{
			nx.cu_move_pending = false;
			c++;
			continue;
		}
		if (s_CuStale) CuTable ();
		if (s_CuCost[nx.cu_pc & 0x3FF] != 0)			// RaspMetal: passable, in one step
		{							// (mode 11: not past a line's start, its restart)
			uint32_t room = mc1 - c;
			if (nx.cu_mode == 3 && nx.mcpl - (uint32_t) line_mc < room) room = nx.mcpl - (uint32_t) line_mc;
			c += CuPass (room);
			continue;
		}
		const uint16_t ins = nx.copper[nx.cu_pc & 0x3FF];
		if (ins & 0x8000)						// WAIT
		{
			const int vpos = ins & 0x1FF, hthresh = ((((ins >> 9) & 0x3F) << 3) + 12) & 0x1FF;
			if (cvc == vpos && hc >= hthresh)
			{
				nx.cu_pc = (nx.cu_pc + 1) & 0x3FF;
				c++;
				continue;
			}
			// unmet: on to where it might be (this line's threshold, or the next copper line's start)
			uint32_t skip;
			if (cvc == vpos && hc < hthresh)
			{
				skip = (uint32_t) (hthresh * 4 - line_mc);
			}
			else
			{
				skip = nx.mcpl - (uint32_t) line_mc;
			}
			c += skip != 0 ? skip : 1;
			continue;
		}
		const uint8_t reg = (ins >> 8) & 0x7F;
		if (reg != 0)
		{
			nx_nr_mc = c;
			nx_dac_src = 2;
			nx_nextreg_write (reg, (uint8_t) ins);
			nx_dac_src = 0;
			nx.cu_move_pending = true;
		}
		nx.cu_pc = (nx.cu_pc + 1) & 0x3FF;
		c++;
	}
}

static uint32_t s_CuDone;		// the copper has run up to this master cycle of the frame

static void CopperTo (uint32_t mc)
{
	if (mc > s_CuDone)
	{
		const uint32_t from = s_CuDone;
		s_CuDone = mc;				// first: the copper's own writes don't come back here
		CopperRun (from, mc);
	}
}

// RaspMetal: the master cycle of the copper's next MOVE to NR 0x02 (an NMI or a reset,
// which the CPU sees at its own time, as jnext's copper run after each instruction), when only passable instructions come
// before it; ~0u otherwise. The CPU's run stops there and the copper is caught up: the copper is otherwise caught up at a
// line's end, and a line's two requests made one NMI (Atic Atac's 22 kHz sample clock: 318 of its 447 NMIs a frame)
static uint32_t CuEventMc (void)
{
	if (nx.cu_mode == 0 || nx.cu_last_mode != nx.cu_mode)
	{
		return ~0u;
	}
	if (s_CuStale) CuTable ();
	unsigned pc = nx.cu_pc & 0x3FF;
	uint32_t t = s_CuDone + (nx.cu_move_pending ? 1u : 0u);
	if (s_CuCost[pc] != 0)
	{
		const int nxt = s_CuNext[pc];
		if (nxt < 0) return ~0u;
		t += CuCycles (pc, (unsigned) nxt);
		pc = (unsigned) nxt;
	}
	const uint16_t ins = nx.copper[pc];
	return (ins & 0x8000) || ((ins >> 8) & 0x7F) != 0x02 ? ~0u : t;
}

// ---- the CPU between events, with the interrupt held at its windows

static uint32_t LineIntMc (void)			// the compare's master cycle this frame (none: past the frame)
{
	const uint32_t target = nx.line_int_target == 0 ? nx.lpf - 1 : (uint32_t) nx.line_int_target - 1;
	const uint32_t reload = CvcReloadMc ();
	for (int side = 0; side < 2; side++)		// the line counted from either load, kept on its own side of it
	{
		const uint32_t vc = (target + nx.min_vactive + nx.lpf - (side == 0 ? nx.cvc_before : nx.cvc_after)) % nx.lpf;
		const uint32_t mc = (vc * nx.mcpl + (nx.hc_ula_zero + 255) * 4) % nx.mcpf;
		if ((mc < reload) == (side == 0)) return mc;
	}
	return 0x7FFFFFFFu;
}

static bool s_Halted;			// HALT executed: NOPs (4 T-states each) until an interrupt
static bool s_Core35;			// z80cpp runs the CPU (at 3.5 MHz, with contention), else z80emu

// ---- the interrupts: the pulse (the ULA's frame interrupt, the line interrupt, 32 T-states each) and the IM2
// controller (the Next's hardware IM2 mode, NR 0xC0 bit 0: zxnext.vhd's im2_control, im2_device and im2_peripheral,
// jnext's Im2Controller). In IM2 mode a request takes its device from S_0 to S_REQ and holds /INT low until the
// acknowledge, which takes the highest priority request (the line 0, the ULA 11: the VHDL's order) to its service
// and puts the vector on the bus, NR 0xC0's bits 7:5 and the device's number times 2; RETI ends the service of the
// highest priority device in it; a device in service holds back those below it. The ULA is the exception: while
// the CPU is not in IM 2 its request is the pulse (zxnext.vhd 192). The CTC's channels are devices 3-6, their
// requests enabled by their control words' bit 7 (NR 0xC5); in pulse mode such a request is a pulse of its own. No
// UART here yet: its slots stay empty.
// In IM2 mode a request is taken at jnext's time (the IM2 line's timing, below); in pulse mode at the
// pulse's (below), jnext's too

enum { S_0, S_REQ, S_ACK, S_ISR };
#define IM2_PEND	INT32_MAX	// a request's line time not found yet

int nx_ins_e, nx_ins_r;			// z80emu's last instruction: its start (cycles into the run), R then (z80user.h)
static const uint8_t Im2Index[NX_IM2_DEVS] = {0, 11, 3, 4, 5, 6, 1, 2, 12, 13};	// by NX_IM2_*: the line, the ULA,
										// the CTC's 0-3, the UARTs' RX, TX
static const uint8_t Im2Order[NX_IM2_DEVS] = {NX_IM2_LINE, NX_IM2_U0RX, NX_IM2_U1RX, NX_IM2_CTC0, NX_IM2_CTC0 + 1,
					      NX_IM2_CTC0 + 2, NX_IM2_CTC0 + 3, NX_IM2_ULA, NX_IM2_U0TX,
					      NX_IM2_U1TX};	// highest priority first
#define PULSE_NONE	INT32_MAX
enum { P_ULA, P_LINE, P_CTC };
static int32_t s_PulseReq[3] = {PULSE_NONE, PULSE_NONE, PULSE_NONE};	// the pulse's requests (the ULA, the line,
					// a CTC channel) waiting for the end of the instruction they fell in: their edges
static struct { bool low, armed; int32_t e1, en; } s_Pulse;	// /INT's pulse: low (from its first CPU edge e1 to
					// its last, en); the CPU's request (armed until taken or past)
static void PulseReq (int src, uint32_t te);

static int CpuIm (void)
{
	if (s_Core35) return nx35_im ();
	return s_Cpu.im == Z80_INTERRUPT_MODE_2 ? 2 : s_Cpu.im == Z80_INTERRUPT_MODE_1 ? 1 : 0;
}

static bool Im2Mode (void)
{
	return nx.im2_c0 & 1;
}

static void Raise (int dev, uint32_t te)		// a device's request at edge te: its status, and in IM2 mode S_REQ
{
	if (dev >= NX_IM2_U0RX) nx.im2_uart_status |= (uint8_t) (1 << (dev - NX_IM2_U0RX));
	else if (dev >= NX_IM2_CTC0) nx.im2_ctc_status |= (uint8_t) (1 << (dev - NX_IM2_CTC0));
	else nx.im2_status |= (uint8_t) (dev == NX_IM2_LINE ? 2 : 1);
	if (!Im2Mode () || dev == NX_IM2_ULA)		// the pulse's (the ULA's in IM2 mode too: while the CPU is
	{						// not in IM 2, decided when it is seen)
		PulseReq (dev == NX_IM2_ULA ? P_ULA : dev == NX_IM2_LINE ? P_LINE : P_CTC, te);
	}
	if (!Im2Mode ()) return;
	if (nx.im2_dev[dev] != S_0) return;		// absorbed: the latch is set until the RETI clears it
	nx.im2_dev[dev] = S_REQ;			// (im2_peripheral.vhd:175, jnext's V22-IM2-01)
	nx.im2_te[dev] = (int32_t) te;
	nx.im2_from[dev] = IM2_PEND;			// its CPU edge found at the end of the instruction it fell in
}

// ---- the UARTs (jnext's uart.cpp, its byte-level engine, after uart.vhd and zxnext.vhd 2639, 1941-1958).
// A byte written while its channel is idle starts on the next master cycle; it takes the prescaler times the frame's
// bits (1 + 5-8 + parity + 1-2 stop), fixed as it starts, and the next one starts as it ends, else the TX empty
// request (NR 0xC6 bit 2, 6). With nothing attached the byte enters its own channel's RX FIFO as it starts (jnext's
// loopback; on the joysticks' pin instead while NR 0x0B gives it the channel: the NCJOY adapter's, nx_ncjoy.c): an RX request when near full (384) or,
// unless NR 0xC6 bit 1 (5) masks it, for each byte. Frame bit 7 holds the channel (reset once). Not here: break, flow
// control, parity and framing errors (jnext's production engine has none either)

#define UART_NONE	INT32_MAX

static int32_t UartByteMc (int ch)
{
	const unsigned p = ((unsigned) nx.uart[ch].msb << 14) | nx.uart[ch].lsb, f = nx.uart[ch].frame;
	const unsigned bits = 1 + 5 + ((f >> 3) & 3) + ((f >> 2) & 1) + ((f & 1) ? 2 : 1);
	return (int32_t) ((p != 0 ? p : 1) * bits);
}

static void UartReq (int dev, bool en, int32_t t)	// a UART's request at edge t: its status, and when enabled
{
	if (en) Raise (dev, (uint32_t) t);
	else nx.im2_uart_status |= (uint8_t) (1 << (dev - NX_IM2_U0RX));
}

static void UartRx (int ch, uint8_t v, int32_t t)	// a byte into a channel's RX FIFO at edge t
{
	if (nx.uart[ch].rx_n >= 512)
	{
		nx.uart[ch].ovf = true;
		return;
	}
	nx.uart[ch].rx[(nx.uart[ch].rx_head + nx.uart[ch].rx_n) & 511] = v;
	nx.uart[ch].rx_n++;
	const uint8_t c6 = (uint8_t) (nx.nr[0xC6] >> (ch ? 4 : 0));
	if (nx.uart[ch].rx_n >= 384 || !(c6 & 2)) UartReq (ch ? NX_IM2_U1RX : NX_IM2_U0RX, (c6 & 3) != 0, t);
}

static bool UartIsNc (int ch)				// the channel as the NCJOY adapter talks: 115,200 baud within 5 %, 8 bits,
{							// no parity; else its bytes would be noise, dropped here
	const unsigned p = ((unsigned) nx.uart[ch].msb << 14) | nx.uart[ch].lsb;
	return p >= 231 && p <= 255 && (nx.uart[ch].frame & 0x9C) == 0x18;
}

void nx_uart_joy_rx (uint8_t v, int32_t t)		// to the channel NR 0x0B gives the joysticks' pins, if it listens to
{							// the right socket (bit 4; zxnext.vhd:3538)
	const int ch = nx.nr[0x0B] & 1;
	if ((nx.nr[0x0B] & 0xB0) == 0xB0 && UartIsNc (ch)) UartRx (ch, v, t);
}

static void UartStart (int ch, int32_t t)		// the next byte sent from edge t
{
	const uint8_t v = nx.uart[ch].tx[nx.uart[ch].tx_head];
	nx.uart[ch].tx_head = (uint8_t) ((nx.uart[ch].tx_head + 1) & 63);
	nx.uart[ch].tx_n--;
	nx.uart[ch].busy = true;
	nx.uart[ch].end = t + UartByteMc (ch);
	nx.uart[ch].start = UART_NONE;
	if ((nx.nr[0x0B] & 0xA0) == 0xA0 && (nx.nr[0x0B] & 1) == ch)
	{						// to the joysticks' pin, both sockets': the NCJOY adapter hears it
		if (UartIsNc (ch))
		{
			nx_ncjoy_to (t);
			nx_ncjoy_byte (v, nx.uart[ch].end);
		}
		return;
	}
	UartRx (ch, v, t);
}

static void UartTo (uint32_t mc)			// both channels' events up to master cycle mc
{
	for (int ch = 0; ch < 2; ch++)
	{
		if (nx.uart[ch].frame & 0x80) continue;
		for (;;)
		{
			if (nx.uart[ch].busy)
			{
				if (nx.uart[ch].end > (int32_t) mc) break;
				nx.uart[ch].busy = false;
				if (nx.uart[ch].tx_n != 0) UartStart (ch, nx.uart[ch].end);
				else UartReq (ch ? NX_IM2_U1TX : NX_IM2_U0TX, (nx.nr[0xC6] >> (ch ? 4 : 0)) & 4, nx.uart[ch].end);
			}
			else if (nx.uart[ch].tx_n != 0 && nx.uart[ch].start <= (int32_t) mc)
			{
				UartStart (ch, nx.uart[ch].start);
			}
			else break;
		}
	}
	nx_ncjoy_to ((int32_t) mc);
}

static uint32_t UartNext (void)				// the next event that can raise a request; ~0 none
{
	if (!(nx.nr[0xC6] & 0x77)) return ~0u;
	int32_t n = nx_ncjoy_next ();
	for (int ch = 0; ch < 2; ch++)
	{
		if (nx.uart[ch].frame & 0x80) continue;
		if (nx.uart[ch].busy && nx.uart[ch].end < n) n = nx.uart[ch].end;
		else if (!nx.uart[ch].busy && nx.uart[ch].tx_n != 0 && nx.uart[ch].start < n) n = nx.uart[ch].start;
	}
	return n == UART_NONE || n < 0 ? ~0u : (uint32_t) n;
}

static void UartChReset (int ch)			// the FIFOs, the byte under way, the overflow; its prescaler and frame kept
{
	nx.uart[ch].rx_head = nx.uart[ch].rx_n = 0;
	nx.uart[ch].tx_head = nx.uart[ch].tx_n = 0;
	nx.uart[ch].busy = nx.uart[ch].ovf = false;
	nx.uart[ch].start = UART_NONE;
}

static void UartReset (bool hard)			// a reset: the selection 0; a hard one also 115,200 baud 8N1
{
	nx.uart_sel = 0;
	if (hard) nx_ncjoy_reset ();			// the adapter, powered by the socket
	for (int ch = 0; ch < 2; ch++)
	{
		UartChReset (ch);
		if (hard)
		{
			nx.uart[ch].msb = 0;
			nx.uart[ch].lsb = 243;
			nx.uart[ch].frame = 0x18;
		}
	}
}

static uint8_t UartRead (unsigned reg, uint32_t mc)	// port 0x143B (0), 0x153B (1), 0x163B (2), 0x133B (3)
{
	UartTo (mc);
	const int ch = nx.uart_sel;
	switch (reg)
	{
	case 0:						// RX: 0 when empty
	{
		if (nx.uart[ch].rx_n == 0) return 0;
		const uint8_t v = nx.uart[ch].rx[nx.uart[ch].rx_head];
		nx.uart[ch].rx_head = (uint16_t) ((nx.uart[ch].rx_head + 1) & 511);
		nx.uart[ch].rx_n--;
		return v;
	}
	case 1: return (uint8_t) ((ch ? 0x40 : 0) | nx.uart[ch].msb);
	case 2: return nx.uart[ch].frame;
	default:					// the status (uart.vhd 358-361), its overflow cleared by the read
	{
		const uint8_t v = (uint8_t) ((nx.uart[ch].tx_n == 0 && !nx.uart[ch].busy ? 0x10 : 0)
					     | (nx.uart[ch].rx_n >= 384 ? 0x08 : 0) | (nx.uart[ch].ovf ? 0x04 : 0)
					     | (nx.uart[ch].tx_n >= 64 ? 0x02 : 0) | (nx.uart[ch].rx_n != 0 ? 0x01 : 0));
		nx.uart[ch].ovf = false;
		return v;
	}
	}
}

static void UartWrite (unsigned reg, uint8_t v, uint32_t mc)	// at edge mc
{
	UartTo (mc);
	const int ch = nx.uart_sel;
	switch (reg)
	{
	case 0:						// the prescaler's 14 low bits, 7 at a time (bit 7: the upper)
		if (v & 0x80) nx.uart[ch].lsb = (uint16_t) ((nx.uart[ch].lsb & 0x7F) | ((v & 0x7F) << 7));
		else nx.uart[ch].lsb = (uint16_t) ((nx.uart[ch].lsb & 0x3F80) | (v & 0x7F));
		break;
	case 1:						// the channel (bit 6); with bit 4 its prescaler's 3 high bits
		nx.uart_sel = (v >> 6) & 1;
		if (v & 0x10) nx.uart[(v >> 6) & 1].msb = v & 7;
		break;
	case 2:						// the frame; bit 7 resets and holds the channel
		if (v & 0x80) UartChReset (ch);
		nx.uart[ch].frame = v;
		if (!(v & 0x80) && nx.uart[ch].tx_n != 0 && !nx.uart[ch].busy) nx.uart[ch].start = (int32_t) mc + 1;
		break;
	default:					// TX: dropped when full
		if (nx.uart[ch].tx_n >= 64) break;
		nx.uart[ch].tx[(nx.uart[ch].tx_head + nx.uart[ch].tx_n) & 63] = v;
		nx.uart[ch].tx_n++;
		if (!nx.uart[ch].busy && nx.uart[ch].start == UART_NONE) nx.uart[ch].start = (int32_t) mc + 1;
		break;
	}
	if (nx.uart[ch].start != UART_NONE && (nx.nr[0xC6] & 0x77)) nx_cpu_break = 1;	// a byte to start: its requests
}										// raised at this instruction's end

void nx_ctc_zc (int ch, uint32_t mc)			// a CTC channel's ZC/TO (nx_ctc.c), at master cycle mc
{
	if (!(nx_ctc_int_en () & (1 << ch)))		// the status only (im2_peripheral.vhd: unqualified)
	{
		nx.im2_ctc_status |= (uint8_t) (1 << ch);
		return;
	}
	Raise (NX_IM2_CTC0 + ch, mc);
}

static uint32_t UlaTe (void)				// the ULA's request edge: the compare + 4 (emulator.cpp's
{							// int_req_edge; int_mc is the compare + 8)
	return nx.int_mc - 4;
}

// The keys as the host set them for this frame, or still those the last frame ended with: an instruction that
// starts at the ULA's request edge or later reads the new ones (jnext's release_guest_view, applied at the end of
// the instruction the edge falls in: "an IN that began before the edge read the old one")
static bool KeysLive (void)
{
	return nx_ins_mc () >= UlaTe ();
}

static uint32_t LineTe (void)				// the line's: its compare (s_LineMc) + 4
{
	return s_LineMc + 4;
}

static void RequestsTo (uint32_t mc)			// the requests whose edge has come by master cycle mc
{
	nx_ctc_advance (mc);
	UartTo (mc);
	if (!s_FrameReq && !nx.ula_int_off && mc >= UlaTe ())
	{
		s_FrameReq = true;
		Raise (NX_IM2_ULA, UlaTe ());
	}
	if (!s_LineReq && nx.line_int_on && mc >= LineTe ())
	{
		s_LineReq = true;
		Raise (NX_IM2_LINE, LineTe ());
	}
}

static void Requests (void)				// the requests whose time has come this frame
{
	RequestsTo (nx.mc);
}

static int Im2Pending (void)				// the device whose request /INT carries, -1 none
{
	if (!Im2Mode ()) return -1;
	for (int k = 0; k < NX_IM2_DEVS; k++)		// in priority order
	{
		const int d = Im2Order[k];
		const uint8_t st = nx.im2_dev[d];
		if (st == S_ACK || st == S_ISR) return -1;	// in service: those below wait
		if (st == S_REQ && !(d == NX_IM2_ULA && CpuIm () != 2)) return d;
	}
	return -1;
}

// The IM2 line's timing as jnext's (GH #265: emulator.cpp's finish_slot_interrupts_full, im2.cpp's
// latch_edges_until and sreq_edge_after; zxnext.vhd:1840, im2_device.vhd:150, t80n.vhd:1742-1772): a request
// latched one master cycle after its edge puts its device in S_REQ on the first CPU edge after that, at the
// instruction's first edge at the earliest, never on the edges ending an opcode fetch's T1 and T2 (the
// instruction's fetches, jnext's 4 T-states each from its start; the next one's after its end); /INT is low from that
// edge and the CPU, sampling it an edge later, takes it at an instruction's end 2 CPU clocks after it or later. The
// edge is found at the end of the instruction the request fell in (one that fell in the DMA's slots or an
// acknowledge: the next instruction's). With the CPU not in IM 2 the request is taken at once (jnext: no line time)
static struct { int32_t start, end; unsigned m1; bool valid; } s_Ins;	// the last instruction or HALT step: its
									// master cycles, its opcode fetches (R)

static int32_t SreqEdge (int32_t at)			// sreq_edge_after, on the last instruction's CPU edges
{
	const int32_t d = (int32_t) nx.div, g = s_Ins.start, end = s_Ins.end;
	int32_t e = g + d;
	if (at >= g)
	{
		const int32_t after = g + ((at - g) / d + 1) * d;
		if (after > e) e = after;
	}
	for (;;)
	{
		bool blocked = false;
		if (e > g && e <= end)
		{
			const int32_t t = (e - g) / d;		// the edge ending T-state t - 1
			blocked = (unsigned) ((t - 1) / 4) < s_Ins.m1 && (t - 1) % 4 < 2;
		}
		else if (e > end && e <= end + 2 * d)	// the next opcode fetch's T1 and T2
		{
			blocked = true;
		}
		if (!blocked) return e;
		e += d;
	}
}

static void Im2Resolve (void)				// the requests the last instruction saw: their line's time
{
	if (!s_Ins.valid || !Im2Mode ()) return;
	for (int dv = 0; dv < NX_IM2_DEVS; dv++)
	{
		if (nx.im2_dev[dv] == S_REQ && nx.im2_from[dv] == IM2_PEND && nx.im2_te[dv] <= s_Ins.end)
		{
			nx.im2_from[dv] = SreqEdge (nx.im2_te[dv] + 1) + 2 * (int32_t) nx.div;
		}
	}
}

static bool Im2Line (void)				// the IM2 line low and seen now
{
	const int dv = Im2Pending ();
	if (dv < 0) return false;
	if (CpuIm () != 2) return true;
	return nx.im2_from[dv] != IM2_PEND && (int32_t) nx.mc >= nx.im2_from[dv];
}

static uint32_t Im2Next (void)				// IM2 mode: the next request's edge (now while one waits for
{							// its line's time), ~0u none: z80emu's run ends there, so the
	if (!Im2Mode ()) return ~0u;			// instruction it falls in is known
	for (int dv = 0; dv < NX_IM2_DEVS; dv++)
	{
		if (nx.im2_dev[dv] == S_REQ && nx.im2_from[dv] == IM2_PEND) return nx.mc;
	}
	uint32_t n = nx_ctc_next_int_mc ();
	if (!s_FrameReq && !nx.ula_int_off && UlaTe () < n) n = UlaTe ();
	if (!s_LineReq && nx.line_int_on && LineTe () < n) n = LineTe ();
	return n;
}

// The pulse as jnext's (im2.cpp's latch_edges_until, emulator.cpp's finish_slot_interrupts_full; zxnext.vhd:2017-2044,
// t80n.vhd:1742-1772): in pulse mode a request (and the ULA's in IM2 mode while the CPU is not in IM 2) is seen at
// the end of the instruction it fell in, its edge then (one that fell in the DMA's slots or an acknowledge: the next
// instruction's, from its start). /INT falls then unless the pulse is on, the same pulse for every source (vector
// 0xFF); low for 36 CPU clocks (32 on the 48K's and +3's timing) from e1, the first CPU edge after the edge. The CPU
// takes it once, at an instruction's end from e1 + 1 CPU clock to en + 1; past that it is gone
static void PulseReq (int src, uint32_t te)
{
	if (s_PulseReq[src] == PULSE_NONE || (int32_t) te < s_PulseReq[src]) s_PulseReq[src] = (int32_t) te;
}

static void PulseResolve (void)				// the requests the last instruction saw: the pulse
{
	if (!s_Ins.valid) return;
	for (;;)
	{
		int k = -1;					// in edge order
		for (int i = 0; i < 3; i++)
		{
			if (s_PulseReq[i] <= s_Ins.end && (k < 0 || s_PulseReq[i] < s_PulseReq[k])) k = i;
		}
		if (k < 0) return;
		const int32_t d = (int32_t) nx.div, g = s_Ins.start;
		const int32_t te = s_PulseReq[k] < g ? g : s_PulseReq[k];
		s_PulseReq[k] = PULSE_NONE;
		if (s_Pulse.low && te >= s_Pulse.en + 1) s_Pulse.low = false;	// the last pulse over by then
		const bool en = k == P_ULA ? !Im2Mode () || CpuIm () != 2 : !Im2Mode ();
		if (en && !s_Pulse.low)
		{
			const int32_t width = nx.timing == NX_TIMING_48 || nx.timing == NX_TIMING_PLUS3 ? 32 : 36;
			s_Pulse.low = s_Pulse.armed = true;
			s_Pulse.e1 = g + ((te - g) / d + 1) * d;
			s_Pulse.en = s_Pulse.e1 + (width - 1) * d;
		}
	}
}

static bool PulseLine (void)				// the pulse's request taken now
{
	if (!s_Pulse.armed) return false;
	const int32_t now = (int32_t) nx.mc, d = (int32_t) nx.div;
	if (now > s_Pulse.en + d)
	{
		s_Pulse.armed = false;				// /INT high again: gone
		return false;
	}
	return now >= s_Pulse.e1 + d;
}

static uint32_t PulseNext (void)			// where z80emu's run ends for the pulse: now while a request
{							// waits (its instruction's end), the request's window, ~0u none
	for (int i = 0; i < 3; i++)
	{
		if (s_PulseReq[i] != PULSE_NONE) return nx.mc;
	}
	const int32_t from = s_Pulse.e1 + (int32_t) nx.div;
	if (s_Pulse.armed && from > (int32_t) nx.mc) return (uint32_t) from;
	return ~0u;
}

static bool IntAsserted (void)
{
	Requests ();
	Im2Resolve ();
	PulseResolve ();
	return Im2Line () || PulseLine ();
}

static void IntTaken (void)				// the acknowledge: the vector on the bus, the source served
{
	const int d = Im2Line () ? Im2Pending () : -1;
	s_Vector = 0xFF;
	if (d >= 0)
	{
		nx.im2_dev[d] = S_ISR;			// S_ACK, then S_ISR once the acknowledge's M1 ends
		s_Vector = (uint8_t) ((nx.im2_c0 & 0xE0) | (Im2Index[d] << 1));
	}
	else
	{
		s_Pulse.armed = false;
	}
}

void nx_im2_reti (void)
{
	for (int k = 0; k < NX_IM2_DEVS; k++)
	{
		const int d = Im2Order[k];
		if (nx.im2_dev[d] == S_ACK || nx.im2_dev[d] == S_ISR)
		{
			nx.im2_dev[d] = S_0;		// its latch cleared too: a request in service is gone
			nx_cpu_break = 1;		// the CPU's run ended: a request it held back taken now
			return;
		}
	}
}

// The IM2 controller's DMA delay (zxnext.vhd:1957-2010, jnext's compose_im2_dma_int_en and step_dma_delay): the DMA
// waits while a device whose bit is set requests or is in service (S_REQ to its RETI; in pulse mode the devices stay
// in S_0). NR 0xCC bit 1 the line, bit 0 the ULA, NR 0xCD bits 3-0 the CTC's channels (bits 7-4 and NR 0xCE's
// UARTs' RX (bits 1|0, 5|4) and TX (2, 6)). NR 0xCC bit 7, the NMI's term
static uint16_t DmaDelayEn (void)			// the enables by our devices' numbers (NX_IM2_*)
{
	const uint8_t ce = nx.nr[0xCE];
	return (uint16_t) (((nx.nr[0xCC] >> 1) & 1) << NX_IM2_LINE | (nx.nr[0xCC] & 1) << NX_IM2_ULA
			   | (nx.nr[0xCD] & 0x0F) << NX_IM2_CTC0 | ((ce & 0x03) ? 1 : 0) << NX_IM2_U0RX
			   | ((ce & 0x30) ? 1 : 0) << NX_IM2_U1RX | ((ce >> 2) & 1) << NX_IM2_U0TX
			   | ((ce >> 6) & 1) << NX_IM2_U1TX);
}

static bool DmaDelayNow (void)				// at an instruction's end: the requests due raised first
{
	if ((nx.nr[0xCC] & 0x80) && (nx.nmi_mf || nx.nmi_dm)) return true;	// an NMI's (zxnext.vhd 2005-2007)
	const uint16_t en = DmaDelayEn ();
	if (en == 0) return false;
	Requests ();
	for (int d = 0; d < NX_IM2_DEVS; d++)
	{
		if ((en >> d & 1) && nx.im2_dev[d] != S_0) return true;
	}
	return false;
}

// z80cpp's view of the interrupt (nx_cpu35.cpp): asserted now; taken (its acknowledge began); the vector
static int32_t s_Ins35Start;		// z80cpp's instruction under way (Run35): its start, R then; not ended yet
static uint8_t s_Ins35R;
static bool s_Ins35Open;
static bool s_CpuTurn;			// the DMA gave the next slot to the CPU at an instruction's end: its acknowledge, or
					// its next instruction, before the DMA's next slot
static bool s_IntChecked;		// z80cpp's /INT check came in this instruction (its requests seen there)

static void Ins35End (void)			// z80cpp's instruction as it ends: s_Ins
{
	s_Ins.start = s_Ins35Start;
	s_Ins.end = (int32_t) nx.mc;
	s_Ins.m1 = (unsigned) ((nx35_r () - s_Ins35R) & 0x7F);
	s_Ins.valid = true;
}

// z80cpp asks at an instruction's end (with interrupts on; LD A,I and LD A,R too, their T-states spent): the
// instruction ends there, and the DMA takes the slots due before the CPU's next, its acknowledge (jnext's order:
// emulator.cpp's step gives a transfer the slot first; z80cpp takes the interrupt in the instruction's own step).
// The slots stop at the run's end (Run35's target: a line's or the frame's), as jnext's frame ends mid-block: a
// block still holding the bus there puts the check off (nx.dma.int_later: a 12 KB continuous block ran a
// third of a frame past the frame's end in BlockRacer). Run35 makes it once the DMA gives the bus back.
static uint32_t s_Run35Target;		// Run35's target, for the DMA's slots at an instruction's end

bool nx_int_active (void)
{
	s_IntChecked = true;
	if (s_Core35 && s_Ins35Open)
	{
		Ins35End ();
		s_Ins35Open = false;
		bool cpu = false;
		while (nx.dma.active && nx.mc < s_Run35Target)
		{
			if (!DmaSlot ())
			{
				cpu = true;
				break;
			}
		}
		if (nx.dma.active && !cpu)		// the run's end with the bus still the DMA's: the check later
		{
			nx.dma.int_later = true;
			s_CpuTurn = false;
			return false;
		}
		s_CpuTurn = nx.dma.active;
	}
	return IntAsserted ();
}

uint16_t nx_cpu_pc (void)		// the CPU's PC (between instructions: the next one's), whichever core runs it
{
	return s_Core35 ? nx35_pc () : (uint16_t) s_Cpu.pc;
}

uint32_t nx_ins_mc (void)		// the master cycle the CPU's instruction under way started at (jnext's audio log
{					// stamps a CPU write with it: its clock moves after the instruction)
	if (s_Core35) return (uint32_t) s_Ins35Start;
	return nx_mc_base + (uint32_t) nx_ins_e * nx.div;
}

void nx_int_taken (void)
{
	s_CpuTurn = false;				// the acknowledge is that slot
	IntTaken ();
}

uint8_t nx_int_vector (void)
{
	return s_Vector;
}

// The CPU changes hands between instructions as the speed crosses 3.5 MHz: z80emu's registers to z80cpp
// or back, MEMPTR and Q with them; PC after a HALT in both
static void CoreSwitch (bool to35)
{
#ifdef NX_NO_CORE35					// a test build: z80emu at every speed, no contention
	to35 = false;
#endif
	if (to35 == s_Core35 || (s_Core35 && nx35_mid_prefix ())) return;	// a prefix's instruction first
	uint16_t r[12];
	if (to35)
	{
		r[0] = s_Cpu.registers.word[Z80_AF]; r[1] = s_Cpu.registers.word[Z80_BC];
		r[2] = s_Cpu.registers.word[Z80_DE]; r[3] = s_Cpu.registers.word[Z80_HL];
		r[4] = s_Cpu.alternates[Z80_AF]; r[5] = s_Cpu.alternates[Z80_BC];
		r[6] = s_Cpu.alternates[Z80_DE]; r[7] = s_Cpu.alternates[Z80_HL];
		r[8] = s_Cpu.registers.word[Z80_IX]; r[9] = s_Cpu.registers.word[Z80_IY];
		r[10] = s_Cpu.registers.word[Z80_SP]; r[11] = (uint16_t) s_Cpu.pc;
		const uint8_t im = s_Cpu.im == Z80_INTERRUPT_MODE_2 ? 2 : s_Cpu.im == Z80_INTERRUPT_MODE_1 ? 1 : 0;
		nx35_load (r, (uint8_t) s_Cpu.i, (uint8_t) s_Cpu.r, im, s_Cpu.iff1, s_Cpu.iff2, s_Halted,
			   (uint16_t) s_Cpu.memptr, s_Cpu.q != 0);
	}
	else
	{
		uint8_t i, rr, im;
		bool iff1, iff2, halted, q;
		uint16_t memptr;
		nx35_save (r, &i, &rr, &im, &iff1, &iff2, &halted, &memptr, &q);
		s_Cpu.registers.word[Z80_AF] = r[0]; s_Cpu.registers.word[Z80_BC] = r[1];
		s_Cpu.registers.word[Z80_DE] = r[2]; s_Cpu.registers.word[Z80_HL] = r[3];
		s_Cpu.alternates[Z80_AF] = r[4]; s_Cpu.alternates[Z80_BC] = r[5];
		s_Cpu.alternates[Z80_DE] = r[6]; s_Cpu.alternates[Z80_HL] = r[7];
		s_Cpu.registers.word[Z80_IX] = r[8]; s_Cpu.registers.word[Z80_IY] = r[9];
		s_Cpu.registers.word[Z80_SP] = r[10]; s_Cpu.pc = r[11];
		s_Cpu.i = i; s_Cpu.r = rr;
		s_Cpu.im = im == 2 ? Z80_INTERRUPT_MODE_2 : im == 1 ? Z80_INTERRUPT_MODE_1 : Z80_INTERRUPT_MODE_0;
		s_Cpu.iff1 = iff1; s_Cpu.iff2 = iff2;
		s_Cpu.memptr = memptr; s_Cpu.q = q;
		s_Halted = halted;
	}
	s_Core35 = to35;
}

static void CpuSync (void)			// z80emu's s_Cpu as the CPU is now, whichever core runs it
{
	if (s_Core35)
	{
		while (nx35_mid_prefix ())		// a frame can end between a prefix and its instruction: the
		{					// instruction first (z80emu holds no half instruction; FUSE's,
			nx35_step ();			// jnext's, prefix and instruction are one step)
		}
		CoreSwitch (false);
		s_Core35 = true;
	}
}

// z80cpp to the target, an instruction at a time (its callbacks advance nx.mc and take the interrupt); back at the
// speed's change or a break (a prefix and its instruction kept together)
static void Run35 (uint32_t target)
{
	s_Run35Target = target;
	while (nx.mc < target)
	{
		if (!nx35_mid_prefix ())
		{
			if (nx.div != 8 || nx_cpu_break) return;
			if (nx.dma.active && !s_CpuTurn && DmaSlot ()) continue;	// the DMA's slot: the CPU waits
			s_CpuTurn = false;
			if (nx.dma.int_later)				// the last instruction's /INT check, put off while the
			{						// DMA held the bus (nx_int_active): its acknowledge
				nx.dma.int_later = false;		// takes this slot, else the next instruction does
				if (nx35_int_check ()) continue;
			}
			if (s_NmiPending)				// the NMI, before the instruction (nx_cpu35.cpp)
			{
				s_NmiPending = false;
				nx35_nmi ();
				if (NmiActive ()) NmiTick ();
				continue;
			}
			if ((nx35_pc () & 0xFFF7) == 0)		// an esxDOS call served instead (nx_esxdos.c); 0x0000
			{
				CpuSync ();
				int pc = s_Cpu.pc;
				const int t = nx_esxdos_trap (&s_Cpu, &pc);
				if (t >= 0)
				{
					s_Cpu.pc = pc;
					s_Core35 = false;
					CoreSwitch (true);
					nx.mc += (uint32_t) t * nx.div;
					s_Ins.valid = false;
					continue;
				}
			}
			s_Ins35Start = (int32_t) nx.mc;
			s_Ins35R = nx35_r ();			// R for its fetches (the IM2 line's timing)
			s_Ins35Open = true;
			s_IntChecked = false;
		}
		nx35_step ();
		if (!nx35_mid_prefix ())			// its end (unless its /INT check ended it): s_Ins, and
		{						// the requests it saw
			if (s_Ins35Open)
			{
				Ins35End ();
				s_Ins35Open = false;
			}
			if (!s_IntChecked)			// interrupts off: the requests seen here
			{
				Requests ();
				Im2Resolve ();
				PulseResolve ();
			}
			if (NmiActive ()) NmiTick ();
			if (nx.div_defer)			// the instruction a NEX loader's speed waited for
			{
				nx.div_defer = false;
				return;
			}
		}
	}
}

static void RunCpuTo (uint32_t target)
{
	if (nx.hold_frames != 0 || nx.cpu_parked || s_ResetPending == 2)	// a NEX's loading delays, loaded only, or
								// a hard reset to come at the frame's end
	{
		nx.div_defer = false;				// the bus idle meanwhile: a waiting speed commits
		if (nx.mc < target)
		{
			nx.mc = target;
		}
		return;
	}
	while (nx.mc < target)
	{
		if (nx.div_next != 0 && !nx.div_defer)			// NR 0x07's speed, between instructions
		{
			if (nx.div_next != nx.div)
			{
				nx.div = nx.div_next;
				MapSlots ();
			}
			nx.div_next = 0;
		}
		CoreSwitch (nx.div == 8);
		if (s_Core35)
		{
			Run35 (target);
		}
		else if (nx.dma.int_later)			// z80emu checks /INT itself before each instruction
		{
			nx.dma.int_later = false;
		}
		else
		{
			if (nx.dma.active && DmaSlot ()) continue;	// the DMA's slot: the CPU waits
			const uint32_t cu = CuEventMc ();		// RaspMetal: the copper's NR 0x02 write
			if (cu < nx.mc)					// passed: the copper up to now, its NMI seen after the
			{						// next instruction
				CopperTo (nx.mc);
				continue;
			}
			if (s_NmiPending)				// the NMI, before /INT (jnext's fuse_z80_nmi: 11 T-states,
			{						// out of HALT, its return address in NR 0xC2/0xC3 too)
				s_NmiPending = false;
				s_Halted = false;
				nx.nr[0xC2] = (uint8_t) s_Cpu.pc;
				nx.nr[0xC3] = (uint8_t) (s_Cpu.pc >> 8);
				nx_mc_base = nx.mc;
				nx.nmi_stackless = (nx.im2_c0 & 8) != 0;
				if (nx.nmi_stackless)		// stackless (NR 0xC0 bit 3; jnext's fuse_z80_nmi_stackless): the two
				{				// writes suppressed, SP still down 2, the same 11 T-states
					s_Cpu.iff2 = s_Cpu.iff1;
					s_Cpu.iff1 = 0;
					s_Cpu.r = (s_Cpu.r & 0x80) | ((s_Cpu.r + 1) & 0x7F);
					s_Cpu.q = 0;
					s_Cpu.registers.word[Z80_SP] = (unsigned short) (s_Cpu.registers.word[Z80_SP] - 2);
					s_Cpu.pc = 0x0066;
					nx.mc += 11u * nx.div;
				}
				else nx.mc += (uint32_t) (nx.floating ? Z80NonMaskableInterruptLatch (&s_Cpu, 0)
								      : Z80NonMaskableInterrupt (&s_Cpu, 0)) * nx.div;
				if (NmiActive ()) NmiTick ();
				continue;
			}
			const bool asserted = IntAsserted ();
			if (asserted && s_Cpu.iff1 && !s_EiGrace)
			{
				s_Halted = false;
				nx_mc_base = nx.mc;
				IntTaken ();
				nx.mc += (uint32_t) (nx.floating ? Z80InterruptLatch (&s_Cpu, s_Vector, 0)
								 : Z80Interrupt (&s_Cpu, s_Vector, 0)) * nx.div;
				if (NmiActive ()) NmiTick ();
				continue;
			}
			uint32_t stop = target;
			if (!s_FrameReq && !nx.ula_int_off && nx.mc < UlaTe () && UlaTe () < stop) stop = UlaTe ();
			if (!s_LineReq && nx.line_int_on && nx.mc < LineTe () && LineTe () < stop) stop = LineTe ();
			const uint32_t ctc = nx_ctc_next_mc ();			// the CTC's next ZC/TO or step
			if (ctc > nx.mc && ctc < stop) stop = ctc;
			const uint32_t ua = UartNext ();			// the UARTs' next byte start or end
			if (ua > nx.mc && ua < stop) stop = ua;
			if (nx.dma.active && nx.dma.waiting && nx.dma.gate > nx.mc && nx.dma.gate < stop) stop = nx.dma.gate;
			if (nx.dma.active && !nx.dma.waiting) stop = nx.mc + 1;	// the DMA again at the next slot: one
										// instruction, or a HALT's step
			const uint32_t next = Im2Next ();		// IM2 mode: the run ends at a request's edge, in
			if (next != ~0u)				// the instruction it falls in (s_Ins: its line's time;
			{						// the DMA delay's latch before it, the run's own)
				if (next <= nx.mc) stop = nx.mc + 1;	// one to find (fell in the DMA's slots or an acknowledge)
				else if (next < stop) stop = next;
			}
			if (cu != ~0u && cu + 1 < stop) stop = cu + 1;	// RaspMetal: to the copper's NR 0x02
			const uint32_t pn = PulseNext ();		// the pulse: a request seen at its instruction's
			if (pn != ~0u)					// end; its window's start
			{
				if (pn <= nx.mc) stop = nx.mc + 1;
				else if (pn < stop) stop = pn;
			}
			const int dq = Im2Mode () && CpuIm () == 2 ? Im2Pending () : -1;	// its line's time to come
			if (dq >= 0 && nx.im2_from[dq] != IM2_PEND && nx.im2_from[dq] > (int32_t) nx.mc
			    && (uint32_t) nx.im2_from[dq] < stop)
			{
				stop = (uint32_t) nx.im2_from[dq];
			}
			if (s_Halted)
			{
				const uint32_t nop = (4 + nx.rwait[(s_Cpu.pc - 1) >> 13 & 7]) * nx.div;
				const uint32_t steps = NmiActive () ? 1 : (stop - nx.mc + nop - 1) / nop;	// the NMI: a slot at a time
				nx.mc += steps * nop;
				s_Cpu.r = (s_Cpu.r & 0x80) | (int) ((s_Cpu.r + steps) & 0x7F);	// each step an opcode fetch: R
												// as the Z80's (jnext's repeat_halt)
				s_Ins.start = (int32_t) (nx.mc - nop);	// the last HALT step: an opcode fetch
				s_Ins.end = (int32_t) nx.mc;
				s_Ins.m1 = 1;
				s_Ins.valid = true;
				if (NmiActive ()) NmiTick ();
				continue;
			}
			int n = (int) ((stop - nx.mc + nx.div - 1) / nx.div);
			// a request asserted with interrupts off: nothing is taken before an EI, so the run goes to its stop and
			// ends at an EI (z80emu's, Z80_EI_STOP); instruction by instruction only while IFF2 is set (a RETN or RETI
			// could copy it to IFF1) or in EI's grace (Abadía Extensum's silence, DI with the ULA's IM2
			// request held, was 52,000 runs a frame); a speed waiting for one instruction
			nx_ei_stop = asserted && !s_Cpu.iff1 && !s_Cpu.iff2;
			// RaspMetal: while an NMI holds the arbiter with no press waiting, a
			// tick only checks the hold (DivMMC's button and automap, the Multiface's active NMI), so the CPU runs to its
			// stop, its run ended where the hold can change (RETN, the automap, the button, a NextREG write: nx_cpu_break)
			// instead of an instruction a run: Atic Atac's handlers, 447 a frame, made 5,500 one-instruction runs a frame
			const bool nmi_step = NmiActive () && !(nx.nmi_state == NX_NMI_HOLD && nx.nmi_press == 0);
			if ((asserted && !nx_ei_stop) || nx.div_defer || nmi_step)
			{
				n = 1;
			}
			nx_mc_base = nx.mc;
			nx.mc += (uint32_t) (nx.floating ? Z80EmulateLatch (&s_Cpu, n, 0) : Z80Emulate (&s_Cpu, n, 0)) * nx.div;
			nx_ei_stop = 0;
			s_Ins.start = (int32_t) (nx_mc_base + (uint32_t) nx_ins_e * nx.div);	// the run's last instruction
			s_Ins.end = (int32_t) nx.mc;					// (z80emu's hook)
			s_Ins.m1 = (unsigned) ((s_Cpu.r - nx_ins_r) & 0x7F);
			s_Ins.valid = true;
			s_EiGrace = s_Cpu.status == Z80_STATUS_EI;
			nx.div_defer = false;
			if (NmiActive ()) NmiTick ();
			if (s_Cpu.status == Z80_STATUS_HALT)
			{
				s_Halted = true;
			}
		}
		if (nx_cpu_break)
		{
			nx_cpu_break = 0;
			if (s_ResetPending == 1)
			{
				Reset (false);
			}
			else if (s_ResetPending == 2)
			{
				return;
			}
		}
	}
}

// ---- the frame

// RaspMetal: each raster line's border colour in the last frame drawn (the Pentagon's 320 lines at most)
static uint32_t s_LineBorder[320];

uint32_t nx_row_border (int row)
{
	int v = row + (int) nx.min_vactive - 32;
	v = v < 0 ? 0 : v >= (int) nx.lpf ? (int) nx.lpf - 1 : v;
	return s_LineBorder[v < 320 ? v : 319] | 0xFF000000U;
}

void nx_run_frame_to (uint32_t *fb, unsigned pitch, int width, int first, int rows)
{
	// NR 0x05 bit 2 and NR 0x03's timing, taken at the frame's edge
	const bool hz60 = (nx.nr[0x05] & 4) && nx.timing_next != NX_TIMING_PENTAGON;
	if (hz60 != nx.hz60 || nx.timing_next != nx.timing)
	{
		nx.hz60 = hz60;
		nx.timing = nx.timing_next;
		TimingInit ();
	}
	const int vbt = (int) nx.min_vactive - 32;		// timing.h's vblank_top: the raw line of row 0
	s_FrameReq = s_LineReq = false;
	nx_ula_log_reset ();
	nx.cvc_before = nx.cvc_after;			// this frame's load of NR 0x64, as it stands
	nx.cvc_after = nx.nr[0x64];
	s_LineMc = LineIntMc ();
	for (uint32_t v = 0; v < nx.lpf; v++)
	{
		const uint32_t end = (v + 1) * nx.mcpl;
		s_LineEnd = end + 4;					// jnext's row ends 4 master cycles (hc 1) into the next line
		RunCpuTo (end);
		CopperTo (end);
		if (s_ResetPending == 1)				// the copper's NR 0x02
		{
			Reset (false);
		}
		const int row = (int) v - vbt;
		if (fb != 0 && v < 320)
		{
			s_LineBorder[v] = nx_border_argb ();		// RaspMetal: the border beyond the window
		}
		if (fb != 0 && row >= first && row < first + rows)
		{
			nx_render_row_w (fb + (size_t) (row - first) * pitch, width, row, NX_LAYER_ALL);
		}
		NrHeldLand ();						// the writes past the line's end, now
	}
	nx_sound_end_frame ();
	s_CuDone = s_CuDone > nx.mcpf ? s_CuDone - nx.mcpf : 0;	// a CPU write's catch-up past the frame's end
	nx_ctc_advance (nx.mc);
	nx_ctc_rebase (nx.mcpf);
	UartTo (nx.mc);						// the UARTs' events this frame, then their times rebased
	for (int ch = 0; ch < 2; ch++)
	{
		if (nx.uart[ch].busy) nx.uart[ch].end -= (int32_t) nx.mcpf;
		if (nx.uart[ch].start != INT32_MAX) nx.uart[ch].start -= (int32_t) nx.mcpf;
	}
	nx_ncjoy_rebase ((int32_t) nx.mcpf);
	nx.dma.gate = nx.dma.gate > nx.mcpf ? nx.dma.gate - nx.mcpf : 0;	// the DMA's wait across the frame's end
	memcpy (nx.keys_seen, nx.keys, sizeof nx.keys_seen);	// what this frame ended with, read until the next one's
	memcpy (nx.ext_keys_seen, nx.ext_keys, sizeof nx.ext_keys_seen);	// interrupt (KeysLive)
	for (int k = 0; k < 3; k++)				// the pulse across the frame's end
	{
		if (s_PulseReq[k] != PULSE_NONE) s_PulseReq[k] -= (int32_t) nx.mcpf;
	}
	if (s_Pulse.low || s_Pulse.armed)
	{
		s_Pulse.e1 -= (int32_t) nx.mcpf;
		s_Pulse.en -= (int32_t) nx.mcpf;
		if (s_Pulse.en + (int32_t) nx.div < 0) s_Pulse.low = s_Pulse.armed = false;	// over last frame
	}
	for (int dv = 0; dv < NX_IM2_DEVS; dv++)				// the IM2 requests' times (a device in S_REQ: the others'
	{							// are set again with its next request), the last instruction's
		if (nx.im2_dev[dv] != S_REQ)
		{
			nx.im2_te[dv] = nx.im2_from[dv] = 0;
			continue;
		}
		nx.im2_te[dv] = nx.im2_te[dv] > INT32_MIN / 2 ? nx.im2_te[dv] - (int32_t) nx.mcpf : nx.im2_te[dv];
		if (nx.im2_from[dv] != IM2_PEND && nx.im2_from[dv] > INT32_MIN / 2) nx.im2_from[dv] -= (int32_t) nx.mcpf;
	}
	if (s_Ins.valid)
	{
		s_Ins.start -= (int32_t) nx.mcpf;
		s_Ins.end -= (int32_t) nx.mcpf;
	}
	nx.mc -= nx.mcpf;
	nx.frame++;
	if (nx.hold_frames != 0)
	{
		nx.hold_frames--;
	}
	if (++nx.flash_count >= 16)
	{
		nx.flash_count = 0;
		nx.flash = !nx.flash;
	}
	if (s_ResetPending == 2)				// NR 0x02's hard reset: power on again (jnext's host cold boot)
	{
		nx_power_on (nx.boot_rom);
	}
}

void nx_run_frame (uint32_t *fb)
{
	nx_run_frame_to (fb, NX_FB_W, NX_FB_W, 0, NX_FB_H);
}

void nx_set_cpu_regs (const uint16_t r[12], uint8_t i, uint8_t rr, uint8_t im, uint8_t iff1, uint8_t iff2, bool halted)
{
	Z80Reset (&s_Cpu);
	s_Core35 = false;				// z80emu holds them; the next run hands them over if at 3.5 MHz
	s_Halted = halted;
	s_Cpu.registers.word[Z80_AF] = r[0];
	s_Cpu.registers.word[Z80_BC] = r[1];
	s_Cpu.registers.word[Z80_DE] = r[2];
	s_Cpu.registers.word[Z80_HL] = r[3];
	s_Cpu.alternates[Z80_AF] = r[4];
	s_Cpu.alternates[Z80_BC] = r[5];
	s_Cpu.alternates[Z80_DE] = r[6];
	s_Cpu.alternates[Z80_HL] = r[7];
	s_Cpu.registers.word[Z80_IX] = r[8];
	s_Cpu.registers.word[Z80_IY] = r[9];
	s_Cpu.registers.word[Z80_SP] = r[10];
	s_Cpu.pc = halted ? (r[11] + 1) & 0xFFFF : r[11];	// jnext's (FUSE's) PC stays on a HALT, z80emu's after it
	s_Cpu.i = i;
	s_Cpu.r = rr;
	s_Cpu.im = im == 2 ? Z80_INTERRUPT_MODE_2 : im == 1 ? Z80_INTERRUPT_MODE_1 : Z80_INTERRUPT_MODE_0;
	s_Cpu.iff1 = iff1;
	s_Cpu.iff2 = iff2;
}

// The machine's timing (timing.cpp's init_timing: zxula_timing.vhd's c_max_hc, c_max_vc, c_min_hactive,
// c_min_vactive, c_int_h, c_int_v), in master cycles: 4 a pixel
static void TimingInit (void)
{
	static const struct { uint16_t hc_max, vc_max, min_hactive, min_vactive, int_h, int_v; } T[4] =
	{
		{447, 311, 128, 64, 116, 0},		// 48K
		{455, 310, 136, 64, 128, 1},		// 128K
		{455, 310, 136, 64, 126, 1},		// +3 (the Next's own)
		{447, 319, 128, 80, 439, 319},		// Pentagon
	};
	const unsigned t = nx.timing & 3;
	unsigned vc_max = T[t].vc_max, min_vactive = T[t].min_vactive, int_v = T[t].int_v;
	if (nx.hz60 && t != NX_TIMING_PENTAGON)
	{
		vc_max = 263; min_vactive = 40; int_v = 0;
	}
	nx.mcpl = (T[t].hc_max + 1u) * 4;
	nx.lpf = vc_max + 1;
	nx.mcpf = nx.mcpl * nx.lpf;
	nx.min_vactive = min_vactive;
	nx.hc_ula_zero = T[t].min_hactive - 11u;
	// the request 4 master cycles after the compare (emulator.cpp's int_req_edge); taken at an instruction's end 8
	// after the compare or later: jnext's acceptances at 28 MHz (22 frames of NextZXOS, after HALT and other
	// instructions, every end up to +7 refused, every one from +8 taken). At 3.5 MHz +6 and +8 take the same
	// boundaries (DreamWalker); 7 and 14 MHz not confirmed
	nx.int_mc = (int_v * (T[t].hc_max + 1u) + T[t].int_h) * 4 + 8;
}

void nx_get_cpu_regs (uint16_t r[12], uint8_t *halted)
{
	CpuSync ();
	r[0] = s_Cpu.registers.word[Z80_AF]; r[1] = s_Cpu.registers.word[Z80_BC];
	r[2] = s_Cpu.registers.word[Z80_DE]; r[3] = s_Cpu.registers.word[Z80_HL];
	r[4] = s_Cpu.alternates[Z80_AF]; r[5] = s_Cpu.alternates[Z80_BC];
	r[6] = s_Cpu.alternates[Z80_DE]; r[7] = s_Cpu.alternates[Z80_HL];
	r[8] = s_Cpu.registers.word[Z80_IX]; r[9] = s_Cpu.registers.word[Z80_IY];
	r[10] = s_Cpu.registers.word[Z80_SP];
	r[11] = (uint16_t) (s_Halted ? s_Cpu.pc - 1 : s_Cpu.pc);
	*halted = s_Halted;
}

void nx_set_cpu_wz (uint16_t memptr, bool q)
{
	s_Cpu.memptr = memptr;
	s_Cpu.q = q;
}

void nx_get_cpu_wz (uint16_t *memptr, bool *q)
{
	CpuSync ();
	*memptr = (uint16_t) s_Cpu.memptr;
	*q = s_Cpu.q != 0;
}

void nx_get_cpu_int (uint8_t *im, bool *iff1, bool *iff2)
{
	CpuSync ();
	*im = s_Cpu.im == Z80_INTERRUPT_MODE_2 ? 2 : s_Cpu.im == Z80_INTERRUPT_MODE_1 ? 1 : 0;
	*iff1 = s_Cpu.iff1 != 0;
	*iff2 = s_Cpu.iff2 != 0;
}

void nx_get_cpu_ir (uint8_t *i, uint8_t *r)
{
	CpuSync ();
	*i = (uint8_t) s_Cpu.i;
	*r = (uint8_t) s_Cpu.r;
}

uint8_t *nx_page_ptr (uint8_t page)
{
	return PagePtr (page, 0);
}

// ---- the resets and power-on: emulator.cpp's init, a soft reset its run with the memory kept

static const nx_clip_t Clip256 = {0, 255, 0, 191};

static void Reset (bool hard)
{
	s_ResetPending = 0;
	nx_cpu_break = 0;
	// the NextREGs (nextreg.cpp's reset): what survives, then the defaults
	uint8_t o[256];
	memcpy (o, nx.nr, sizeof o);
	memset (nx.nr, 0, sizeof nx.nr);
	nx.nr[0x00] = 0x0A;					// the machine ID: the Next
	nx.nr[0x01] = 0x32;					// the core's version, 3.02
	nx.nr[0x05] = o[0x05];
	nx.nr[0x06] = (uint8_t) (o[0x06] | 0xA0);
	// NR 0x08 (jnext's emulator.cpp, after zxnext.vhd:1115-1120 and 4935): bits 5-0 (ACB stereo, the internal speaker,
	// the DACs, port 0xFF's read, TurboSound, issue 2) survive a soft reset, bit 6 (no contention) doesn't; power-on and
	// a hard reset 0x10. Until 0.5.5 test 4 every reset cleared it, so the firmware's settings were lost at its soft reset
	// into NextZXOS (ABC stereo for its ACB: Eldritch Force)
	nx.nr[0x08] = hard ? 0x10 : (uint8_t) (o[0x08] & 0x3F);
	nx.nr[0x09] = (uint8_t) (o[0x09] & 0xEF);
	nx.nr[0x0A] = o[0x0A];
	nx.nr[0x0B] = 0x01;
	nx.nr[0x0E] = 0x03;
	nx.nr[0x10] = o[0x10];
	nx.nr[0x11] = o[0x11];
	nx.nr[0x12] = 0x08;
	nx.nr[0x14] = nx.nr[0x4A] = nx.nr[0x4B] = 0xE3;
	nx.nr[0x42] = 0x07;
	nx.nr[0x4C] = 0x0F;
	nx.nr[0x6E] = 0x2C;					// the tilemap's bases (tilemap.cpp's reset)
	nx.nr[0x6F] = 0x0C;
	nx.nr[0x7F] = o[0x7F];
	nx.nr[0x80] = (uint8_t) ((o[0x80] & 15) * 0x11);
	nx.nr[0x8A] = o[0x8A];
	nx.nr[0x8C] = (uint8_t) ((o[0x8C] & 15) * 0x11);
	nx.nr[0xB8] = 0x83;					// DivMMC's automap entry points (divmmc.cpp's reset)
	nx.nr[0xB9] = 0x01;
	nx.nr[0xBB] = 0xCD;
	const bool ports_reset = o[0x85] & 0x80, bus_reset = !(o[0x89] & 0x80);
	for (int r = 0x82; r <= 0x84; r++) nx.nr[r] = ports_reset ? 0xFF : o[r];
	nx.nr[0x85] = ports_reset ? (uint8_t) ((o[0x85] & 0x80) | 0x0F) : (uint8_t) (o[0x85] & 0x8F);
	for (int r = 0x86; r <= 0x88; r++) nx.nr[r] = bus_reset ? 0xFF : o[r];
	nx.nr[0x89] = bus_reset ? (uint8_t) ((o[0x89] & 0x80) | 0x0F) : (uint8_t) (o[0x89] & 0x8F);
	static const uint8_t Mmu[8] = {0xFF, 0xFF, 0x0A, 0x0B, 0x04, 0x05, 0x00, 0x01};
	memcpy (nx.slot_page, Mmu, 8);
	memcpy (nx.nr + 0x50, Mmu, 8);
	nx.nr_sel = 0x24;
	nx.dt_lock = false;

	// the video state (palette.cpp's, layer2.cpp's, sprites.cpp's, tilemap.cpp's resets): the palettes, the sprites'
	// attributes and patterns kept
	nx.l2_on = false;
	nx.l2_bank = 8;
	nx.l2_shadow = 11;
	nx.l2_res = nx.l2_pal_off = 0;
	nx.l2_sx = 0;
	nx.l2_sy = 0;
	nx.l2_clip = Clip256;
	nx.tm_on = nx.tm_80col = nx.tm_force_attr = nx.tm_text = nx.tm_512 = nx.tm_over_ula = false;
	nx.tm_default_attr = 0;
	nx.tm_transp = 0x0F;
	nx.tm_map_base = TmBase (0x2C);
	nx.tm_def_base = TmBase (0x0C);
	nx.tm_sx = 0;
	nx.tm_sy = 0;
	nx.tm_clip = (nx_clip_t) {0, 159, 0, 255};
	nx.spr_on = nx.spr_over_border = nx.spr_border_clip = nx.spr_zero_on_top = false;
	nx.spr_transp = 0xE3;
	nx.spr_clip = Clip256;
	nx.spr_dirty = true;
	nx.ula_on = true;
	nx.ula_bank7 = false;
	nx.border = 0;
	nx.ula_clip = Clip256;
	nx.prio = nx.blend = 0;
	nx.fallback = nx.transp_rgb = 0xE3;
	nx.stencil = false;
	memset (nx.pal_second, 0, sizeof nx.pal_second);
	nx.pal_index = nx.pal_target = 0;
	nx.pal_no_inc = nx.pal_9first = false;
	nx.pal_9byte = 0;
	nx.spr_slot = nx.spr_byte = nx.spr_nr_slot = 0;
	nx.spr_pat_addr = 0;
	nx.spr_pat_msb = 0;
	memset (nx.clip_idx, 0, sizeof nx.clip_idx);

	// the machine
	nx.port_7ffd = nx.port_1ffd = nx.port_dffd = nx.port_123b = nx.port_ff = nx.port_fe = 0;
	nx.l2_map_offset = 0;
	nx.div = 8;						// 3.5 MHz
	nx.div_next = 0;
	nx.div_defer = false;
	nx.hold_frames = 0;
	nx.cpu_parked = false;
	nx.line_int_on = nx.ula_int_off = false;
	nx_joy_keymap_reset ();					// the joysticks' keymap as the COE (jnext: each reset)
	nx.im2_c0 = nx.im2_status = 0;				// the IM2 controller: pulse mode, every device in S_0
	memset (nx.im2_dev, 0, sizeof nx.im2_dev);
	memset (nx.im2_te, 0, sizeof nx.im2_te);
	memset (nx.im2_from, 0, sizeof nx.im2_from);
	s_Ins.valid = false;
	nx.c4_expbus = true;
	nx.line_int_target = 0;
	nx.cu_pc = nx.cu_waddr = 0;
	nx.cu_mode = nx.cu_last_mode = nx.cu_stored = 0;
	nx.cu_move_pending = false;
	memset (&nx.dma, 0, sizeof nx.dma);
	nx.dma.rd_mask = 0x7F;
	nx.dma.mode = 1;					// continuous (dma.cpp's reset), timing 3 cycles
	nx.dma.a_timing = nx.dma.b_timing = 1;
	nx.dma.a_mode = nx.dma.b_mode = 1;
	memset (nx.dac, 0x80, sizeof nx.dac);
	nx_ctc_reset ();
	nx.im2_ctc_status = 0;
	s_PulseReq[P_ULA] = s_PulseReq[P_LINE] = s_PulseReq[P_CTC] = PULSE_NONE;
	memset (&s_Pulse, 0, sizeof s_Pulse);
	s_EiGrace = false;
	nx.ay_chip = 0;
	memset (nx.ay_sel, 0, sizeof nx.ay_sel);
	memset (nx.ay, 0, sizeof nx.ay);
	for (int c = 0; c < 3; c++) nx.ay[c][7] = 0xFF;		// every channel off (ym2149.vhd:184-186, jnext's reset)
	nx.dm_hold = nx.dm_map = false;
	nx.dm_ctl = 0;
	NmiReset ();						// the arbiter, the Multiface (its type kept), DivMMC's button
	UartReset (hard);					// the UARTs: their prescalers and frames kept by a soft reset
	nx.p3_special_old = false;
	nx.rom_in_sram = true;
	// the boot ROM again if configuration mode is still on (zxnext.vhd:5109-5111)
	if (nx.config_mode && nx.boot_rom != 0)
	{
		nx.boot_rom_on = true;
	}
	nx_sd_reset (hard);
	nx_i2c_reset ();

	// the CPU (z80_cpu.cpp's reset): AF, AF', SP all ones, PC, I, R, the interrupts 0, IM 0; power-on the rest 0
	uint16_t r[12];
	uint8_t halted;
	nx_get_cpu_regs (r, &halted);
	if (hard)
	{
		memset (r, 0, sizeof r);
	}
	r[0] = r[4] = r[10] = 0xFFFF;
	r[11] = 0;
	nx_set_cpu_regs (r, 0, 0, 0, 0, 0, false);
	s_FrameReq = s_LineReq = false;
	MapSlots ();
	nx.cvc_before = nx.cvc_after = nx.nr[0x64];
	s_LineMc = LineIntMc ();
	nx_sound_reset ();
}

void nx_power_on (const uint8_t *boot_rom)
{
	memset (nx.ram, 0, NX_RAM_BYTES);
	memset (nx.ram, 0xFF, 65536);		// the ROMs' 64 KB as jnext powers on (its ROM buffer's fill): the firmware reads
						// a bank before loading it, and its path depends on what it finds
	memset (nx.bram5, 0, sizeof nx.bram5);
	memset (nx.bram7, 0, sizeof nx.bram7);
	memset (nx.spr_attr, 0, sizeof nx.spr_attr);
	memset (nx.spr_pat, 0, sizeof nx.spr_pat);
	memset (nx.copper, 0, sizeof nx.copper);
	nx_copper_changed ();
	memset (nx.nr, 0, sizeof nx.nr);
	memset (nx.keys, 0xFF, sizeof nx.keys);			// no key held until the host says (as a state's load)
	memset (nx.keys_seen, 0xFF, sizeof nx.keys_seen);
	memset (nx.ext_keys_seen, 0, sizeof nx.ext_keys_seen);
	// the palettes' defaults (palette.cpp's hard reset): the ULA's 16 colours repeated, Layer 2's and the sprites'
	// RRRGGGBB, the tilemap's black
	static const uint16_t Ula[16] = {0x000, 0x005, 0x140, 0x145, 0x028, 0x02D, 0x168, 0x16D,
					 0x000, 0x007, 0x1C0, 0x1CF, 0x038, 0x03F, 0x1F8, 0x1FF};
	memset (nx.pal, 0, sizeof nx.pal);
	memset (nx.pal_prio, 0, sizeof nx.pal_prio);
	for (int b = 0; b < 2; b++)
	{
		for (int i = 0; i < 256; i++)
		{
			nx.pal[NX_PAL_ULA][b][i] = Ula[i & 15];
			nx.pal[NX_PAL_L2][b][i] = nx.pal[NX_PAL_SPR][b][i] = Rgb8To333 ((uint8_t) i);
		}
	}
	nx_palette_all ();
	// what power-on gives the NextREGs a reset keeps (emulator.cpp's init)
	nx.nr[0x05] = 0x41;
	nx.nr[0x06] = 0xA0;
	nx.nr[0x0A] = 0x01;
	nx.nr[0x10] = 0x04;
	nx.nr[0x11] = 0x03;
	nx.nr[0x7F] = 0xFF;
	nx.nr[0x85] = 0x80;
	nx.boot_rom = boot_rom;
	nx.boot_rom_on = boot_rom != 0;
	nx.latch = 0xFF;				// the SRAM latch powers on as 0xFF, no reset term (jnext's mmu.h)
	nx.config_mode = true;
	nx.nr04_bank = 0;
	nx.mtype = NX_MT_NEXT;
	nx.nr03_type = NX_MT_PLUS3;
	nx.timing = nx.timing_next = NX_TIMING_PLUS3;
	nx.hz60 = false;
	nx.reset_type = 4;
	nx.mc = 0;
	nx.frame = 0;
	nx.flash_count = 0;
	nx.flash = false;
	TimingInit ();
	Reset (true);
	for (int r = 0x86; r <= 0x88; r++) nx.nr[r] = 0xFF;
	nx.nr[0x89] = 0x8F;
}

void nx_machine_init (void)
{
	nx.timing_next = nx.timing;
	TimingInit ();
	if (nx.div == 0)
	{
		nx.div = 8;
	}
	nx.latch = 0xFF;				// a state keeps no SRAM latch (nx.h)
	MapSlots ();
	nx.cvc_before = nx.cvc_after = nx.nr[0x64];	// a state at a frame's edge: one load
	s_LineMc = LineIntMc ();
	s_PulseReq[P_ULA] = s_PulseReq[P_LINE] = s_PulseReq[P_CTC] = PULSE_NONE;	// no pulse (states keep none)
	memset (&s_Pulse, 0, sizeof s_Pulse);
	nx_sound_reset ();
}
