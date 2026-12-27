// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext: the lean ZX Spectrum Next emulator's core, one C code path for the Pi and the PC. This
// header is the machine's state and the functions around it; P1 builds it up, checked frame by frame against
// jnext (whose sources, citing the Next's VHDL, are the reference for the hardware's behaviour: their files are
// named where a rule comes from).
//
// The picture is jnext's framebuffer: 640 x 256 ARGB, the Next's 320 x 256 (256 x 192 in the middle, a border
// of 32 around) with each pixel doubled across, as jnext's Renderer (FB_WIDTH, DISP_X = 64, DISP_Y = 32).
#ifndef NX_H
#define NX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_FB_W		640
#define NX_FB_H		256
#define NX_DISP_X	64		// the 256 x 192 display's left edge in the framebuffer
#define NX_DISP_Y	32
#define NX_RAM_BYTES	(2048 * 1024)
#define NX_IM2_DEVS	10		// the IM2 controller's devices here (NX_IM2_*)

enum { NX_PAL_ULA, NX_PAL_L2, NX_PAL_SPR, NX_PAL_TM };	// the four palettes, each two banks of 256

// A CTC channel (nx_ctc.c, jnext's CtcChannel): its control word's bits 7-3, time constant, down-counter, prescaler,
// state
typedef struct { uint8_t ctrl, tc, counter, prescaler, state; } nx_ctc_chan_t;
typedef struct { uint16_t x1, x2, y1, y2; } nx_clip_t;

typedef struct
{
	// memory: SRAM as jnext lays it out with the ROM in SRAM (MMU page p at (p + 0x20) * 8 KB; the ROMs in its
	// first 64 KB), banks 5 and 7's BRAMs apart
	uint8_t *ram;
	uint8_t bram5[16384], bram7[8192];
	bool rom_in_sram;		// the Next's layout; the 48K, 128K, +3 and Pentagon: banks 5 and 7 in SRAM, no BRAMs
	uint8_t slot_page[8];

	uint8_t nr[256];		// the NextREG file as last written

	// palettes: 9-bit colours, each entry's priority bits (NR 0x44's second byte, bits 7:6: kept for every palette
	// and read back by NR 0x44 as jnext's palette.cpp does; only Layer 2's draw); the active bank of each;
	// derived ARGB and 8-bit
	uint16_t pal[4][2][256];
	uint8_t pal_prio[4][2][256];
	bool pal_second[4];
	uint32_t argb[4][2][256];
	uint8_t rgb8[4][2][256];

	// Layer 2 (NR 0x12, 0x13, 0x16, 0x17, 0x70, 0x71, 0x18; port 0x123B)
	bool l2_on;
	uint8_t l2_bank, l2_shadow, l2_res, l2_pal_off;
	uint16_t l2_sx;
	uint8_t l2_sy;
	nx_clip_t l2_clip;

	// the tilemap (NR 0x6B, 0x6C, 0x6E, 0x6F, 0x2F-0x31, 0x4C, 0x1B)
	bool tm_on, tm_80col, tm_force_attr, tm_text, tm_512, tm_over_ula;
	uint8_t tm_default_attr, tm_transp;
	uint32_t tm_map_base, tm_def_base;	// bank 5 offsets, or bank 7's with NX_BANK7
	uint16_t tm_sx;
	uint8_t tm_sy;
	nx_clip_t tm_clip;

	// sprites (NR 0x15, 0x19, 0x4B; ports 0x303B, 0x57, 0x5B)
	bool spr_on, spr_over_border, spr_border_clip, spr_zero_on_top;
	uint8_t spr_transp;
	nx_clip_t spr_clip;
	uint8_t spr_attr[128][5];
	bool spr_dirty;			// the attributes changed: the renderer resolves them again
	uint8_t spr_pat[16384];

	// the ULA (NR 0x68, 0x1A, 0x26, 0x27; port 0xFE)
	bool ula_on, flash, ula_bank7;	// ula_bank7: the shadow screen (bank 7)
	uint8_t border;
	nx_clip_t ula_clip;

	// the compositor (NR 0x15 bits 4-2, 0x68's blend and stencil, 0x4A, 0x14)
	uint8_t prio, blend, fallback, transp_rgb;
	bool stencil;

	// ---- the running machine (nx_machine.c)

	uint8_t *rd[8], *wr[8];		// where the CPU's reads and writes in each 8 KB slot go
	// the SRAM's port-A data latch (GH #587, jnext 1.5; zxnext_top_issue2.vhd:1355-1370): a read nothing answers (a
	// page past the SRAM in slots 2-7, Layer 2's mapping past it) gives the last byte the SRAM gave port A. Reads
	// keeping it go through lrd and lmask and leave their byte in *lto: z80emu's latch build while a slot floats
	// (nx_z80latch.c), the DMA and the 3.5 MHz core always (nx_machine.c's MapSlots)
	uint8_t *lrd[8];		// rd, or the latch itself in a floating slot (lmask 0)
	uint16_t lmask[8];		// 0x1FFF, or 0
	uint8_t *lto[8];		// the latch for SRAM; latch_sink for the BRAMs (pages 0x0A, 0x0B, 0x0E) and floating slots
	uint8_t latch, latch_sink;	// latch: 0xFF at power-on, no reset; not in a state (0xFF after a load, jnext's default)
	bool floating;			// a slot reads nothing: z80emu's latch build runs
	uint8_t rwait[8];		// the T-states each read there waits: 1 at 28 MHz but for bank 7's BRAM
	bool ula_wr[8];			// writes there reach a screen's bytes (bank 5's or 7's first page): logged for the ULA
	bool l2_wr[8];			// writes there reach Layer 2's shown bitmap, while it is on: logged for its fetches
	bool tm_wr[8];			// writes there reach banks 5 and 7, while the tilemap is on: logged for its fetches
	uint8_t sink[8192];		// writes to the ROM, and to pages past the SRAM
	uint8_t open_bus[8192];		// reads of a page past the SRAM (0xE0 and up, slots 2-7): the floating bus, 0xFF
	uint8_t rom[65536];		// the machine's ROM when it isn't in SRAM (rom_in_sram off: jnext's legacy machine
					// types, 48.rom, 128.rom or plus3.rom from the card, 0xFF beyond)
	uint8_t port_7ffd, port_1ffd, port_dffd, port_123b, port_ff, nr_sel;
	uint8_t port_fe;		// the last OUT to the ULA (any even port): bit 4 EAR, bit 3 MIC, read back in bit 6
	uint8_t l2_map_offset;		// port 0x123B's bank offset (written with bit 4 set)

	// the palette's write port (NR 0x40, 0x41, 0x43, 0x44)
	uint8_t pal_index, pal_target;
	bool pal_no_inc, pal_9first;
	uint8_t pal_9byte;

	// the sprites' ports (0x303B, 0x57, 0x5B) and NextREGs (0x34-0x39, 0x75-0x79)
	uint8_t spr_slot, spr_byte, spr_nr_slot;	// spr_nr_slot: NR 0x34's, bit 7 the pattern half (jnext's mirror)
	uint16_t spr_pat_addr;
	uint8_t spr_pat_msb;
	uint8_t cvc_before, cvc_after;	// NR 0x64 as the line count's reloads gave it: before this frame's reload, from it on		// the pattern half set by port 0x303B or the tie (jnext's pattern_slot_msb_)

	uint8_t clip_idx[4];		// the clip windows' write index: Layer 2, sprites, ULA, tilemap

	// timing (jnext's video/timing.cpp for the machine's timing; 28 MHz master cycles)
	uint8_t timing;			// NX_TIMING_*
	bool hz60;
	uint32_t mcpl, lpf, mcpf;	// master cycles a line, lines a frame, master cycles a frame
	uint32_t min_vactive, int_mc;	// the display's first line; the frame interrupt's position
	uint32_t hc_ula_zero;		// the raw pixel where the ULA's line count steps (c_min_hactive - 11)
	uint32_t div;			// master cycles a CPU T-state: 8, 4, 2, 1 (NR 0x07)
	uint32_t div_next;		// NR 0x07's, taken after the instruction (jnext's bus-idle commit), or 0
	bool div_defer;			// div_next held until the CPU's next instruction has run (a NEX loader's write: jnext
					// commits it on the bus's next idle, after the program's first instruction)
	uint32_t mc;			// the frame's master cycle now
	uint32_t frame;
	uint8_t flash_count;
	uint32_t hold_frames;		// the CPU held before a NEX program starts (its loading delays)
	bool cpu_parked;		// a NEX loaded but not run (PC 0)

	// interrupts (NR 0x22, 0x23)
	bool line_int_on, ula_int_off;
	// the IM2 interrupt controller (nx_machine.c): NR 0xC0 as written (bits 7:5 the vector, 3 stackless NMI, 0 the
	// hardware IM2 mode), the devices' states (NX_IM2_*: S_0, S_REQ, S_ACK, S_ISR), the status (NR 0xC8: bit 1 the
	// line, 0 the ULA; NR 0xC9: the CTC's channels), NR 0xC4 bit 7
	uint8_t im2_c0, im2_dev[NX_IM2_DEVS], im2_status, im2_ctc_status, im2_uart_status;	// UART status: NX_IM2_U0RX's
									// bit 0 to NX_IM2_U1TX's bit 3
	// each device's request in S_REQ (jnext's timing of the IM2 line, nx_machine.c): its edge, and the master cycle
	// from which the CPU takes it (S_REQ's CPU edge + 2 CPU clocks; INT32_MAX while that edge is to be found), on
	// the frame's timeline
	int32_t im2_te[NX_IM2_DEVS], im2_from[NX_IM2_DEVS];
	bool c4_expbus;
	// the DACs (nx_sound.c): channels A-D, 0x80 at rest (Specdrum, Covox, SoundDrive, NR 0x2C-0x2E)
	uint8_t dac[4];
	// the CTC (nx_ctc.c): four channels, the edge they have reached (master cycles on the frame's timeline), the
	// chained triggers in flight (edges to go, 0 none)
	nx_ctc_chan_t ctc[4];
	uint32_t ctc_mc;
	uint8_t ctc_trg[4];
	uint16_t line_int_target;

	// the copper (NR 0x60-0x64)
	uint16_t copper[1024];
	uint16_t cu_pc, cu_waddr;
	uint8_t cu_mode, cu_last_mode, cu_stored;
	bool cu_move_pending;

	// DMA (port 0x6B, zxnDMA; the parts programs use)
	struct
	{
		uint16_t a, b, len;
		uint16_t ca, cb;	// the counters LOAD sets from A and B and a transfer moves
		bool a_to_b, a_io, b_io;
		uint8_t a_mode, b_mode;	// 0 decrement, 1 increment, 2 fixed
		uint8_t a_timing, b_timing;
		uint8_t wr_next[8], wr_n;	// the bytes a register still takes
		uint8_t mode;		// WR4: 0 byte, 1 continuous, 2 burst
		uint32_t transferred;
		uint16_t count;		// the block's bytes so far (the read sequence's counter)
		bool active, waiting, restart;	// transferring (ENABLE to the block's end), in the prescaler's wait,
						// WR5's auto-restart
		uint8_t presc;		// port B's prescaler (WR2's timing byte with bit 5): 32 x it master cycles a byte
		uint32_t gate;		// the wait's end: the last byte's start + 32 x the prescaler
		uint8_t rd_mask, rd_seq;	// the read sequence: WR6 0xBB's mask, the next field (0 status .. 6 port B high)
		bool eob, one;		// the status: the block ended, at least one byte (cleared once idle)
		bool start;		// asking for the bus (dma.vhd's START_DMA): the IM2 controller's delay checked first
		bool delay, delay_prev;	// the IM2 controller's DMA delay (NR 0xCC-0xCE) as the last instruction ended, and
					// as the one before it ended (jnext's latch, refreshed after instructions only)
		bool cpu;		// an instruction (or acknowledge) since the DMA's last slot: the delay to refresh
		bool int_later;		// 3.5 MHz: an instruction's /INT check put off, as the run ended with the DMA
					// still holding the bus (nx_int_active): made once the DMA gives the bus back
		bool zilog;		// RaspMetal (TX-1696): programmed through port 0x0B, the Z80-DMA's
					// (jnext's z80_compat_, latched at each access): LOAD, CONTINUE and the
					// auto-restart start the count at 0xFFFF, a block one byte longer
	} dma;

	// the keyboard: 8 half-rows, active low; the Next's extra keys (NR 0xB0, 0xB1); the joysticks; the mouse
	uint8_t keys[8], ext_keys[2];
	// the keys the last frame ended with: what the machine reads until this frame's ULA interrupt edge, so a
	// host's change between frames shows from the interrupt (jnext's guest view, after FUSE's spectrum.c: input
	// after z80_interrupt). Copied at each frame's end and from a state's keys
	uint8_t keys_seen[8], ext_keys_seen[2];
	// the two joystick connectors' lines (zxnext.vhd:3441-3442, active high): bit 0 right, 1 left, 2 down, 3 up,
	// 4 B (fire 1), 5 C (fire 2), 6 A, 7 Start, 8 Y, 9 Z, 10 X, 11 Mode; as NR 0x05's modes put them on ports
	// 0x1F and 0x37, the keyboard's rows and NR 0xB2 (nx_machine.c's Joy*)
	uint16_t joy[2];
	// the joysticks' keymap (membrane_stick.vhd's 64 x 6-bit RAM, keyjoy_64_6.coe): a cell's row (bits 5:3) and column
	// (2:0) for each line in each keyboard mode; NR 0x28 bit 7 (it), NR 0x28 bit 0 and NR 0x29 the address, NR 0x2B
	// writing the user-defined mode's cells
	uint8_t joy_keymap[64], joy_km_sel;
	uint16_t joy_km_addr;
	uint8_t mouse_x, mouse_y, mouse_buttons, mouse_wheel;	// the Kempston mouse: buttons bit 0 right, 1 left, 2 middle

	uint8_t ay_chip, ay_sel[3], ay[3][16];

	// DivMMC (port 0xE3; the automap's entry points in NR 0xB8-0xBB, enabled by NR 0x0A bit 4): its ROM at SRAM
	// page 8, its 128 KB of RAM from page 16 (jnext's layout); hold: mapped from the instruction after an entry
	bool dm_hold, dm_map;		// dm_map: what the slots show now
	bool dm_button;			// the DRIVE button's NMI under way: its automap at 0x0066 (divmmc.vhd's button_nmi)
	// the NMI (zxnext.vhd 2089-2170, as jnext's nmi_source.cpp): the arbiter's state (NX_NMI_*: idle, fetch, hold,
	// end) and latches, the presses to take at the next instruction's end, NR 0x02's pending bits read back; the
	// Multiface (multiface.vhd: its NMI active, invisible, its memory enabled)
	uint8_t nmi_state, nmi_press;
	bool nmi_mf, nmi_dm, nmi_pend_mf, nmi_pend_dm;
	bool mf_nmi_active, mf_invisible, mf_enable;
	bool nmi_stackless;		// the last NMI taken stackless (NR 0xC0 bit 3): the next RETN or RETI returns to NR 0xC3:C2
	// the UARTs (ports 0x133B-0x163B: jnext's uart.cpp, byte by byte, after uart.vhd): channel 0 the ESP's,
	// 1 the Pi's; port 0x153B's selection. Each: its prescaler (17 bits: msb's 3 over lsb's 14), its frame (port 0x163B
	// as written), its FIFOs (RX 512 bytes, TX 64), the byte under way (busy, its end a master cycle of the frame) or
	// the next one's start (INT32_MAX: none), RX's overflow. Nothing attached: a byte enters its own channel's RX as it
	// starts (jnext's loopback)
	uint8_t uart_sel;
	struct { uint16_t lsb, rx_head, rx_n; uint8_t msb, frame, tx_head, tx_n; bool busy, ovf; int32_t end, start;
		 uint8_t rx[512], tx[64]; } uart[2];
	// the NCJOY adapter on the right joystick socket (nx_ncjoy.c): the session, the command's bytes matched,
	// the packet under way (pos 12: none) and its number; times in the frame's master cycles: the next byte's arrival,
	// the next packet's start, the last "NCJOY", the last byte from the machine. nc_pad: the pad as the platform sets it,
	// the packet's bytes 3 to 10: LX LY RX RY (128 the centre, Y down), LT RT, the buttons (NX_NC_*) low and high
	struct { bool on, rumble; uint8_t match, pos, seq, pkt[12]; int32_t next, due, renewed, last; } nc;
	uint8_t nc_pad[8];
	uint8_t dm_ctl;			// port 0xE3: CONMEM (bit 7), MAPRAM (6, sticky), the bank (3-0)
	bool p3_special_old;		// the +3's all-RAM paging was on at the last change

	// the boot: the boot ROM over 0x0000-0x3FFF for reads until NR 0x03 is written; configuration mode
	// (the ROM's slots read and write SRAM's 16 KB bank NR 0x04); the machine type and timing NR 0x03 sets (the
	// timing taken at the next frame's edge); NR 0x02's reset count
	const uint8_t *boot_rom;	// 8 KB (nx_power_on's), NULL for none
	bool boot_rom_on, config_mode, dt_lock;
	uint8_t nr04_bank;
	uint8_t mtype;			// NX_MT_*: the memory's machine type (the ROM's paging); power-on's NX_MT_NEXT
	uint8_t nr03_type;		// NR 0x03's machine type field as read (power-on's 3)
	uint8_t timing_next, reset_type;
} nx_t;

#define NX_BANK7	0x80000000u

enum { NX_IM2_LINE, NX_IM2_ULA, NX_IM2_CTC0, NX_IM2_U0RX = 6, NX_IM2_U1RX, NX_IM2_U0TX, NX_IM2_U1TX };	// the IM2
						// controller's devices here (priorities 0, 11, 3-6, 1, 2, 12, 13: CTC 0-3 are
						// NX_IM2_CTC0 + 0-3)

enum { NX_TIMING_48, NX_TIMING_128, NX_TIMING_PLUS3, NX_TIMING_PENTAGON };
enum { NX_MT_NEXT, NX_MT_48, NX_MT_128, NX_MT_PLUS3, NX_MT_PENTAGON };	// NR 0x03's machine types (0: power-on's)

extern nx_t nx;

// Colours after a palette entry changed (or all: nx_palette_all)
void nx_palette_entry (int kind, int bank, int index);
void nx_palette_all (void);

// One framebuffer row (0..255), 640 ARGB pixels; layers: NX_LAYER_* bits to draw (all: NX_LAYER_ALL), as jnext's
// --delayed-screenshot-layers for the checks
enum { NX_LAYER_ULA = 1, NX_LAYER_L2 = 2, NX_LAYER_SPR = 4, NX_LAYER_TM = 8, NX_LAYER_ALL = 15 };
void nx_render_row (uint32_t *out, int row, unsigned layers);
// The same at out_width pixels: 640, or 320 (the Next's own; 640-wide content averaged in pairs)
void nx_render_row_w (uint32_t *out, int out_width, int row, unsigned layers);

// A state converted from a jnext snapshot (tools/jns2nx.py); 0 on success
int nx_load_state (const char *dir);
// The same from one file in memory (.nxs: "NXS1", the text's length (32-bit LE), ram, bram5, bram7, the
// sprite patterns, state.txt; tools/jns2nx.py writes it); 0 on success
int nx_load_nxs (const uint8_t *data, size_t size);
// The running machine as an .nxs at path (written between frames; the machine's ROM after the text when
// it is apart from SRAM), with a line "made TEXT" (the base's key: what it was made from); 0 on success
int nx_save_nxs (const char *path, const char *made);
// An .nxs's "made" line's text into out (at most n bytes); false if it has none
bool nx_nxs_made (const uint8_t *data, size_t size, char *out, size_t n);

// NextZXOS brought to its Command Line by our own boot, as jnext's warm start (nx_warm.c): after
// nx_power_on with the SD image, nx_warm_begin; then nx_warm_step runs one frame (drawn nowhere) and types what
// NextZXOS waits for, until it returns NX_WARM_DONE (the machine is the base: nx_save_nxs it) or NX_WARM_FAILED
enum { NX_WARM_BOOT, NX_WARM_WELCOME, NX_WARM_MENU, NX_WARM_COMMAND, NX_WARM_DONE, NX_WARM_FAILED };
void nx_warm_begin (void);
int nx_warm_step (void);			// the step it is at (NX_WARM_*)
unsigned nx_warm_frames (void);			// frames run so far (jnext's nominal: 760 at 50 Hz)
const char *nx_warm_why (void);			// after NX_WARM_FAILED: what it was waiting for, or what is wrong

// ---- the running machine (nx_machine.c)

void nx_machine_init (void);			// after a state is loaded: the memory map, timing, the CPU's registers
void nx_run_frame (uint32_t *framebuffer);	// one frame; each row drawn into framebuffer (640 x 256) at its line's end
// One frame, rows first .. first + rows - 1 drawn at width pixels (640 or 320) into fb, pitch pixels a row
void nx_run_frame_to (uint32_t *fb, unsigned pitch, int width, int first, int rows);
// RaspMetal: the colour a pixel outside the 320 x 256 window takes, as a real Next's raster shows
// it (the ULA's border, or the fallback, NR 0x4A, where the ULA is off or its border is the transparent colour)
uint32_t nx_border_argb (void);
// That colour for a window row (-16 .. 271: the 16 rows above and below a Next's 576p shows) as the last frame drawn by
// nx_run_frame_to had it at that row's raster line; a row the raster doesn't have (60 Hz) the nearest line's
uint32_t nx_row_border (int row);
void nx_nextreg_write (uint8_t reg, uint8_t value);
void nx_copper_changed (void);			// RaspMetal: the copper's list rewritten (its table made again)
extern uint32_t nx_nr_mc;			// the master cycle of the NextREG write being made, ~0: nx.mc (its callers set it)
uint8_t nx_nextreg_read (uint8_t reg);
uint8_t nx_in (uint16_t port, uint32_t mc);		// a port, at master cycle mc of the frame
void nx_out (uint16_t port, uint8_t value, uint32_t mc);
// AF BC DE HL AF' BC' DE' HL' IX IY SP PC, as jnext's snapshot (PC on the HALT when halted)
void nx_set_cpu_regs (const uint16_t regs[12], uint8_t i, uint8_t r, uint8_t im, uint8_t iff1, uint8_t iff2, bool halted);
void nx_get_cpu_regs (uint16_t regs[12], uint8_t *halted);	// the same order and PC convention
void nx_set_cpu_wz (uint16_t memptr, bool q);	// MEMPTR and Q (F written by the last instruction): after nx_set_cpu_regs
void nx_get_cpu_wz (uint16_t *memptr, bool *q);
void nx_get_cpu_ir (uint8_t *i, uint8_t *r);
void nx_get_cpu_int (uint8_t *im, bool *iff1, bool *iff2);	// the interrupt mode (0-2), the flip-flops
// The CTC (nx_ctc.c): reset; moved on to master cycle mc; its next event's master cycle (~0u idle); a channel's
// port written or read at mc; the channels' interrupt enables (NR 0xC5); the frame's end; nx_ctc_zc, a channel's
// ZC/TO at mc (nx_machine.c's IM2 controller)
void nx_ctc_reset (void);
void nx_ctc_advance (uint32_t mc);
uint32_t nx_ctc_next_mc (void);
uint32_t nx_ctc_next_int_mc (void);		// the next ZC/TO that can interrupt, or sooner; ~0u none
void nx_ctc_write (int ch, uint8_t v, uint32_t mc);
uint8_t nx_ctc_read (int ch, uint32_t mc);
uint8_t nx_ctc_int_en (void);
void nx_ctc_set_int_en (uint8_t mask);
void nx_ctc_rebase (uint32_t mcpf);
void nx_ctc_zc (int ch, uint32_t mc);
void nx_im2_reti (void);			// RETI executed (both cores): the device in service, highest first, done
uint8_t *nx_page_ptr (uint8_t page);		// an 8 KB page as the MMU maps it (not 0xFF)

// Power on: memory cleared, every register at its reset value, the CPU at 0x0000 in boot_rom (8 KB, the
// Next's nextboot.rom; NULL: none, the ROM's slots in configuration mode); nx.ram allocated by the caller
void nx_power_on (const uint8_t *boot_rom);
extern const uint8_t nx_bootrom[8192];		// nx_bootrom.c: components/metalnext/roms/nextboot.rom, built in

// The SD card (nx_sd.c): an image file behind the SPI ports, written only when writable; NULL or "": none.
// nx_sd_open reads and writes the file through stdio; nx_sd_open_disk takes the host's sectors instead (the Pi's
// rmimage: the file's clusters mapped onto our card's sectors once, no FatFs seeks); close is called on closing
typedef struct
{
	uint64_t sectors;					// 512 bytes each
	bool (*read) (void *ctx, uint64_t sector, uint8_t *buf);
	bool (*write) (void *ctx, uint64_t sector, const uint8_t *buf);
	void (*close) (void *ctx);				// or NULL
	void *ctx;
	bool (*read_n) (void *ctx, uint64_t sector, uint8_t *buf, unsigned count);	// several sectors in one read, or
								// NULL (RaspMetal: CMD18's read-ahead)
} nx_sd_disk_t;
int nx_sd_open (const char *path, bool writable);
int nx_sd_open_disk (const nx_sd_disk_t *disk, bool writable);
void nx_sd_close (void);
void nx_sd_ready (void);			// after nx_sd_open_disk: initialized, SDHC, as NextZXOS's boot leaves it
void nx_sd_reset (bool hard);
void nx_spi_cs (uint8_t value);			// port 0xE7
void nx_spi_write (uint8_t value);		// port 0xEB
uint8_t nx_spi_read (void);

// The real-time clock (nx_rtc.c): a DS1307 on the I2C bus of ports 0x103B and 0x113B. nx_rtc_now, set by the host,
// gives the local time and returns true; NULL, or false (no time known yet): no clock answers, as without the RTC
void nx_i2c_reset (void);
void nx_i2c_write (bool sda, uint8_t value);	// port 0x103B (SCL) or 0x113B (SDA)
uint8_t nx_i2c_read (bool sda);
extern bool (*nx_rtc_now) (struct tm *now);

// A NEX program (its file in memory) loaded onto the machine, which holds a NextZXOS-resident state, as .nexload
// does (nx_nex.c); 0 on success, else why says (V1.3 only with allow_v13)
int nx_nex_load (const uint8_t *file, size_t size, bool allow_v13, char *why, size_t why_len);
size_t nx_nex_need (const uint8_t header[512], bool allow_v13);	// the bytes nx_nex_load needs; 0: not one
// The 48K BASIC ROM (ROM 3) paged as NextZXOS leaves it for a program a dot command starts: 7FFD bit 4, 1FFD bit 2 set
void nx_rom3_handover (void);
// Whether the last NEX loaded asked for its file kept open (file_handle), and where the bank loading left it
bool nx_nex_handle (uint32_t *payload);

// The esxDOS stand-in (nx_esxdos.c): RST 0x08's file calls served from folder (NULL or "": off), writes only when
// writable
void nx_esxdos_root (const char *folder, bool writable);
// The stand-in's handle 2: the NEX file at path, read-only from pos (nx_nex_handle's); after nx_esxdos_root
void nx_esxdos_nex (const char *path, uint32_t pos);
// the current folder under the root (a name alone is looked for there; "/name" or "C:name" from the
// root), "" the root; reset by nx_esxdos_root. And a guard: false for a path (the root's, as resolved) no program may
// write or remove (MetalNext: the card's boot files), NULL none
void nx_esxdos_cwd (const char *folder);
void nx_esxdos_guard (bool (*writable) (const char *path));
// Quick mode's program gone back to NextZXOS: with the stand-in on, the CPU about to fetch at 0x0000 with the ROM
// in slot 0 (a jump to 0, RST 0: NextZXOS's restart, which has no card here) or the program's reset by NR 0x02. Cleared by
// nx_esxdos_root; nx_esxdos_leave marks it (nx_machine.c's NR 0x02), only while the stand-in is on
bool nx_esxdos_left (void);
void nx_esxdos_leave (void);
// the regions read through the host's own mapping of a file (the Pi: rmimage's clusters, mapped once: FatFs's seeks
// walk a big file's cluster chain): open fills disk (its sectors the file's from 0) and returns true; NULL or
// false: stdio
void nx_esxdos_region_opener (bool (*open) (const char *path, nx_sd_disk_t *disk));
extern unsigned nx_z80n_unknown;			// Z80N opcodes the core doesn't do yet

// The 3.5 MHz CPU (nx_cpu35.cpp): z80cpp with the ULA's contention; nx_machine.c hands the registers over
// (AF BC DE HL AF' BC' DE' HL' IX IY SP PC, PC after a HALT) as the speed crosses 3.5 MHz
uint8_t nx35_im (void);				// z80cpp's interrupt mode (0-2)
void nx35_load (const uint16_t r[12], uint8_t i, uint8_t rr, uint8_t im, bool iff1, bool iff2, bool halted,
		uint16_t memptr, bool q);
void nx35_save (uint16_t r[12], uint8_t *i, uint8_t *rr, uint8_t *im, bool *iff1, bool *iff2, bool *halted,
		uint16_t *memptr, bool *q);
void nx35_step (void);
void nx35_nmi (void);			// the NMI's acknowledge (jnext's fuse_z80_nmi)
bool nx35_int_check (void);		// a put-off /INT check: true if the interrupt was taken
bool nx35_mid_prefix (void);
uint16_t nx35_pc (void);
uint8_t nx35_r (void);
void nx_ula_write (uint8_t *p, uint8_t old, uint32_t mc);	// nx_video.c: a write into a screen's bytes at master
						// cycle mc, logged for the row's draw
void nx_l2_write (uint8_t *p, uint8_t old, uint32_t mc);	// the same for Layer 2's bitmap
void nx_l2_wr_flags (void);			// nx_machine.c: nx.l2_wr again (Layer 2 on or off, its bank or mode)
void nx_tm_write (uint8_t *p, uint8_t old, uint32_t mc);	// the same for the tilemap's banks 5 and 7
void nx_l2_reg_write (uint32_t mc);		// nx_video.c: Layer 2's bank or scroll about to change at master cycle mc
void nx_ula_log_reset (void);

// The NMI buttons: the Multiface's (the Next's NMI button, F9 on its keyboard) and DivMMC's (DRIVE, F10).
// A press is one instruction slot, as jnext's strobe: taken only while NR 0x06 enables it (bit 3, bit 4)
enum { NX_NMI_MF = 1, NX_NMI_DRIVE = 2 };
enum { NX_NMI_IDLE, NX_NMI_FETCH, NX_NMI_HOLD, NX_NMI_END };
void nx_nmi_button (int button);
void nx_hotkey (int f);				// the FPGA's F1-F8 (F1, F4 the resets; F3 50/60 Hz, F8 the speed, as NR 0x06 allows)
int nx_stackless_retn (unsigned *pc);	// a RETN or RETI now: 1 with the stackless NMI's return address (no stack read)

// The fetches that can change DivMMC's mapping: the RSTs, NMI, the tape traps, the unmap range, 0x3Dxx
#define NX_DM_ENTRY(a)	((a) < 0x40 || ((a) >> 8) == 0x3D || ((a) & 0xFFF8) == 0x1FF8 || (a) == 0x66		\
			 || (unsigned) ((a) - 0x04C6) <= 0x056A - 0x04C6)

// ---- the sound (nx_sound.c): rendered up to each port write's master cycle; 48 kHz stereo
void nx_sound_advance (uint32_t mc);
void nx_sound_ay_select (uint8_t value, uint32_t mc);	// port 0xFFFD
void nx_sound_ay_write (uint8_t value, uint32_t mc);	// port 0xBFFD
void nx_sound_fe (uint8_t value, uint32_t mc);		// port 0xFE: EAR, MIC
void nx_sound_end_frame (void);
const int16_t *nx_sound_take (int *n);			// the frames since the last call, left and right
void nx_sound_reset (void);				// after a state is loaded
void nx_sound_dac (int ch, uint8_t value, uint32_t mc);	// a DAC channel (0-3: A-D) written
// A test's view of the DACs (nxrun): each write, its source (0 the CPU, 1 DMA, 2 the copper, 3 the CPU by NextREG) in nx_dac_src
extern void (*nx_dac_log) (int ch, uint8_t value, uint32_t mc);
// Quick mode's base carries the state our boot leaves: a change to it (a reset value, the boot's path)
// bumps this, so a base made before is made again (apps/metalnext's key). 2: the AYs' register 7 reset to 0xFF;
// 3: NR 0x08's bits 5-0 kept through the firmware's soft reset (its stereo mode and internal speaker); 4: NR 0x11
// masked as a real Next's (the boot's write left 0x80, 0x00 now)
#define NX_BASE_VERSION 4
#define NX_NEX_START_MC 16		// where jnext's NEX starts in the frame (its warm start's clock, nx_nex.c)
#define NX_NEX_START_R 0x7E		// R as jnext's NEX starts (its warm start's)
#define NX_NEX_START_FLASH 6		// FLASH's frame count as jnext's NEX starts (off; toggled at 16)
extern void (*nx_ay_log) (int chip, int reg, uint8_t value, uint32_t mc);	// each AY register write that lands
uint32_t nx_ins_mc (void);			// the CPU's instruction under way: its start's master cycle
uint16_t nx_cpu_pc (void);			// the CPU's PC, whichever core runs it
// nx_ncjoy.c: the NCJOY adapter; its buttons
enum { NX_NC_A = 0x0001, NX_NC_B = 0x0002, NX_NC_X = 0x0004, NX_NC_Y = 0x0008, NX_NC_BACK = 0x0010, NX_NC_GUIDE = 0x0020,
       NX_NC_START = 0x0040, NX_NC_L3 = 0x0080, NX_NC_R3 = 0x0100, NX_NC_LB = 0x0200, NX_NC_RB = 0x0400, NX_NC_UP = 0x0800,
       NX_NC_DOWN = 0x1000, NX_NC_LEFT = 0x2000, NX_NC_RIGHT = 0x4000, NX_NC_SHARE = 0x8000 };
void nx_ncjoy_reset (void);
bool nx_ncjoy_active (void);				// a program is reading it: the right socket's joystick lines are released
bool nx_ncjoy_rumble (void);				// a rumble asked for since the last call
uint8_t nx_ncjoy_crc (const uint8_t *p, int n);
void nx_ncjoy_byte (uint8_t v, int32_t t);
int32_t nx_ncjoy_next (void);
void nx_ncjoy_to (int32_t mc);
void nx_ncjoy_rebase (int32_t frame);
void nx_uart_joy_rx (uint8_t v, int32_t t);		// nx_machine.c: a byte arrived on the right socket's pin 9
void nx_joy_keymap_reset (void);			// the joysticks' keymap as the COE (a reset; a state without one)
extern uint8_t nx_dac_src;			// a DAC or AY write's source: 0 the CPU, 1 the DMA, 2 the copper, 3 the CPU through a NextREG

#ifdef __cplusplus
}
#endif

#endif
