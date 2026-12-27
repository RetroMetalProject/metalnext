// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext: a state converted from a jnext snapshot (tools/jns2nx.py): the memory files and state.txt's lines,
// "key values...", into the video state and the running machine's. The checks of P1 start from these.
// And the running machine written back as the same (quick mode's base, made by our own boot).
#include "nx.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ReadFile (const char *dir, const char *name, uint8_t *to, size_t n)
{
	char path[256];
	snprintf (path, sizeof path, "%s/%s", dir, name);
	FILE *f = fopen (path, "rb");
	if (f == NULL)
	{
		return -1;
	}
	const size_t got = fread (to, 1, n, f);
	fclose (f);
	return got == n ? 0 : -1;
}

static void Hex (const char *s, uint8_t *to, size_t n)
{
	for (size_t i = 0; i < n; i++)
	{
		unsigned v = 0;
		if (sscanf (s + 2 * i, "%2x", &v) != 1)
		{
			return;
		}
		to[i] = (uint8_t) v;
	}
}

static void Palette (const char *s, int kind)		// 512 entries, 16-bit little-endian: the first bank, the second
{
	static uint8_t raw[1024];
	memset (raw, 0, sizeof raw);
	Hex (s, raw, sizeof raw);
	for (int i = 0; i < 512; i++)
	{
		nx.pal[kind][i >> 8][i & 0xFF] = (uint16_t) ((raw[2 * i] | (raw[2 * i + 1] << 8)) & 0x1FF);
	}
}

static void Clip (const char *v, nx_clip_t *c)
{
	unsigned a, b, d, e;
	if (sscanf (v, "%u %u %u %u", &a, &b, &d, &e) == 4)
	{
		c->x1 = (uint16_t) a; c->x2 = (uint16_t) b; c->y1 = (uint16_t) d; c->y2 = (uint16_t) e;
	}
}

static uint16_t s_Wz;					// the "wz" line: MEMPTR and Q, 0 without it
static bool s_Q;
static bool s_Im2;					// an "im2" line seen
static bool s_Ctc, s_DmaRd, s_DmaT, s_DmaD, s_Dac, s_Im2T, s_JoyKm, s_Nmi, s_Uart;	// "ctc", "dmard", "dmat", "dmad", "dac",
										// "im2t", "joykm", "nmi", "uart" seen

// "ctc": the CTC's edge (master cycles), its 4 triggers in flight, each channel's control, constant, counter,
// prescaler and state, the 4 channels' IM2 states, 0 (once their requests latched), NR 0xC9
static bool ParseCtc (const char *v)
{
	unsigned a[31];
	for (int i = 0; i < 31; i++)
	{
		char *end;
		a[i] = (unsigned) strtoul (v, &end, 10);
		if (end == v) return false;
		v = end;
	}
	nx.ctc_mc = a[0];
	for (int ch = 0; ch < 4; ch++)
	{
		const unsigned *c = a + 5 + 5 * ch;
		nx.ctc_trg[ch] = (uint8_t) a[1 + ch];
		nx.ctc[ch].ctrl = (uint8_t) c[0]; nx.ctc[ch].tc = (uint8_t) c[1]; nx.ctc[ch].counter = (uint8_t) c[2];
		nx.ctc[ch].prescaler = (uint8_t) c[3]; nx.ctc[ch].state = (uint8_t) c[4];
		nx.im2_dev[NX_IM2_CTC0 + ch] = (uint8_t) (a[25 + ch] & 3);
	}
	nx.im2_ctc_status = (uint8_t) (a[30] & 15);
	return true;
}

static void ParseLine (const char *line, const char *key, uint16_t regs[12], uint8_t irq[6])
{
	const char *v = line + strlen (key);
	while (*v == ' ')
	{
		v++;
	}
	unsigned a[16];
	int n;
	char b5[4], b7[4];
	static char h0[64], h1[64], h2[64];
	if (strcmp (key, "slots") == 0)			Hex (v, nx.slot_page, 8);
	else if (strcmp (key, "nr") == 0)		Hex (v, nx.nr, 256);
	else if (strcmp (key, "pal_ula") == 0)		Palette (v, NX_PAL_ULA);
	else if (strcmp (key, "pal_l2") == 0)		Palette (v, NX_PAL_L2);
	else if (strcmp (key, "pal_spr") == 0)		Palette (v, NX_PAL_SPR);
	else if (strcmp (key, "pal_tm") == 0)		Palette (v, NX_PAL_TM);
	else if (strcmp (key, "l2prio") == 0)		Hex (v, &nx.pal_prio[NX_PAL_L2][0][0], 512);
	else if (strcmp (key, "ulaprio") == 0)		Hex (v, &nx.pal_prio[NX_PAL_ULA][0][0], 512);	// (older
	else if (strcmp (key, "sprprio") == 0)		Hex (v, &nx.pal_prio[NX_PAL_SPR][0][0], 512);	// states: 0)
	else if (strcmp (key, "tmprio") == 0)		Hex (v, &nx.pal_prio[NX_PAL_TM][0][0], 512);
	else if (strcmp (key, "sprattr") == 0)		Hex (v, &nx.spr_attr[0][0], 640);
	else if (strcmp (key, "l2clip") == 0)		Clip (v, &nx.l2_clip);
	else if (strcmp (key, "tmclip") == 0)		Clip (v, &nx.tm_clip);
	else if (strcmp (key, "sprclip") == 0)		Clip (v, &nx.spr_clip);
	else if (strcmp (key, "ulaclip") == 0)		Clip (v, &nx.ula_clip);
	else if (strcmp (key, "pal_second") == 0 && sscanf (v, "%u %u %u %u", &a[0], &a[1], &a[2], &a[3]) == 4)
	{
		for (int k = 0; k < 4; k++) nx.pal_second[k] = a[k] != 0;
	}
	else if (strcmp (key, "l2") == 0
		 && sscanf (v, "%u %u %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6]) == 7)
	{
		nx.l2_on = a[0]; nx.l2_bank = (uint8_t) a[1]; nx.l2_shadow = (uint8_t) a[2];
		nx.l2_res = (uint8_t) a[3]; nx.l2_pal_off = (uint8_t) a[4]; nx.l2_sx = (uint16_t) a[5];
		nx.l2_sy = (uint8_t) a[6];
	}
	else if (strcmp (key, "tm") == 0
		 && sscanf (v, "%u %u %u %u %u %u %u %u %3s %u %3s %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4],
			    &a[5], &a[6], &a[7], b5, &a[8], b7, &a[9], &a[10], &a[11]) == 14)
	{
		nx.tm_on = a[0]; nx.tm_80col = a[1]; nx.tm_force_attr = a[2]; nx.tm_text = a[3]; nx.tm_512 = a[4];
		nx.tm_over_ula = a[5]; nx.tm_default_attr = (uint8_t) a[6]; nx.tm_transp = (uint8_t) a[7];
		nx.tm_map_base = (b5[0] == '7' ? NX_BANK7 : 0) | a[8];
		nx.tm_def_base = (b7[0] == '7' ? NX_BANK7 : 0) | a[9];
		nx.tm_sx = (uint16_t) a[10]; nx.tm_sy = (uint8_t) a[11];
	}
	else if (strcmp (key, "spr") == 0 && sscanf (v, "%u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5)
	{
		nx.spr_on = a[0]; nx.spr_over_border = a[1]; nx.spr_border_clip = a[2]; nx.spr_zero_on_top = a[3];
		nx.spr_transp = (uint8_t) a[4];
	}
	else if (strcmp (key, "ula") == 0 && sscanf (v, "%u %u %u %u", &a[0], &a[1], &a[2], &a[3]) == 4)
	{
		nx.ula_on = a[0]; nx.flash = a[1]; nx.border = (uint8_t) a[2]; nx.ula_bank7 = a[3];
	}
	else if (strcmp (key, "mem") == 0 && sscanf (v, "%u", &a[0]) == 1)
	{
		nx.rom_in_sram = a[0];
	}
	else if (strcmp (key, "regs") == 0
		 && sscanf (v, "%x %x %x %x %x %x %x %x %x %x %x %x", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6],
			    &a[7], &a[8], &a[9], &a[10], &a[11]) == 12)
	{
		for (int k = 0; k < 12; k++) regs[k] = (uint16_t) a[k];
	}
	else if (strcmp (key, "irq") == 0
		 && sscanf (v, "%x %x %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) == 6)
	{
		for (int k = 0; k < 6; k++) irq[k] = (uint8_t) a[k];
	}
	else if (strcmp (key, "clock") == 0 && sscanf (v, "%u %u", &a[0], &a[1]) == 2)
	{
		nx.div = a[0]; nx.mc = a[1]; nx.div_next = 0; nx.div_defer = false;
	}
	else if (strcmp (key, "machine") == 0 && sscanf (v, "%u %u", &a[0], &a[1]) == 2)
	{
		nx.timing = (uint8_t) a[0]; nx.hz60 = a[1];
	}
	else if (strcmp (key, "mtype") == 0 && sscanf (v, "%u %u", &a[0], &a[1]) == 2)
	{
		nx.mtype = (uint8_t) a[0]; nx.nr03_type = (uint8_t) a[1];
	}
	else if (strcmp (key, "boot") == 0 && sscanf (v, "%u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5)
	{
		nx.boot_rom_on = a[0] && nx.boot_rom != 0; nx.config_mode = a[1]; nx.nr04_bank = (uint8_t) a[2];
		nx.dt_lock = a[3]; nx.reset_type = (uint8_t) a[4];
	}
	else if (strcmp (key, "ports") == 0
		 && sscanf (v, "%u %u %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6]) == 7)
	{
		nx.port_7ffd = (uint8_t) a[0]; nx.port_1ffd = (uint8_t) a[1]; nx.port_dffd = (uint8_t) a[2];
		nx.port_123b = (uint8_t) a[3]; nx.port_ff = (uint8_t) a[4]; nx.nr_sel = (uint8_t) a[5];
		nx.l2_map_offset = (uint8_t) a[6];
	}
	else if (strcmp (key, "im2") == 0 && sscanf (v, "%x %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) == 6)
	{							// the IM2 controller: NR 0xC0, the line's and the
		nx.im2_c0 = (uint8_t) (a[0] & 0xE9);		// ULA's states, 0 (once their requests latched), NR 0xC8,
		nx.im2_dev[NX_IM2_LINE] = (uint8_t) (a[1] & 3);	// NR 0xC4 bit 7
		nx.im2_dev[NX_IM2_ULA] = (uint8_t) (a[2] & 3);
		nx.im2_status = (uint8_t) (a[4] & 3); nx.c4_expbus = a[5] != 0;
		s_Im2 = true;
	}
	else if (strcmp (key, "ctc") == 0 && ParseCtc (v))
	{
		s_Ctc = true;
	}
	else if (strcmp (key, "dmard") == 0 && sscanf (v, "%u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5)
	{							// the DMA's read side: the counter, the mask, the
		nx.dma.count = (uint16_t) a[0]; nx.dma.rd_mask = (uint8_t) a[1];	// next field, the status
		nx.dma.rd_seq = (uint8_t) (a[2] % 7); nx.dma.eob = a[3] != 0; nx.dma.one = a[4] != 0;
		s_DmaRd = true;
	}
	else if (strcmp (key, "dmat") == 0 && sscanf (v, "%u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5)
	{							// the DMA's transfer: active, in its wait, auto-restart,
		nx.dma.active = a[0] != 0; nx.dma.waiting = a[1] != 0;	// the prescaler, the wait's end
		nx.dma.restart = a[2] != 0; nx.dma.presc = (uint8_t) a[3]; nx.dma.gate = a[4];
		s_DmaT = true;
	}
	else if (strcmp (key, "dmad") == 0 && (n = sscanf (v, "%u %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5])) >= 4)
	{							// the IM2 controller's DMA delay: asking for the bus,
		nx.dma.start = a[0] != 0; nx.dma.delay = a[1] != 0;	// the latch, the latch before, an instruction
		nx.dma.delay_prev = a[2] != 0; nx.dma.cpu = a[3] != 0;	// since the DMA's last slot; an /INT check
		nx.dma.int_later = n >= 5 && a[4] != 0;			// put off (older states have none); the
		nx.dma.zilog = n >= 6 && a[5] != 0;			// Z80-DMA's port (older states have none)
		s_DmaD = true;
	}
	else if (strcmp (key, "im2t") == 0)			// the IM2 requests' edges and line times (10 + 10; 6 + 6 before
	{							// the UARTs)
		int t[20], n = 0, k = 0;
		const char *q = v;
		while (k < 20 && sscanf (q, "%d%n", &t[k], &n) == 1) { k++; q += n; }
		const int devs = k == 20 ? 10 : k == 12 ? 6 : 0;
		for (int d = 0; d < devs; d++) { nx.im2_te[d] = t[d]; nx.im2_from[d] = t[devs + d]; }
		if (devs != 0) s_Im2T = true;
	}
	else if (strcmp (key, "uart") == 0 && sscanf (v, "%u %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) == 6)
	{							// the selection, the UART devices' states and status
		nx.uart_sel = (uint8_t) (a[0] & 1);
		for (int d = 0; d < 4; d++) nx.im2_dev[NX_IM2_U0RX + d] = (uint8_t) (a[1 + d] & 3);
		nx.im2_uart_status = (uint8_t) (a[5] & 15);
		s_Uart = true;
	}
	else if ((strcmp (key, "uart0") == 0 || strcmp (key, "uart1") == 0))	// a channel: its registers, the byte under way,
	{								// its FIFOs in hex ("-" empty)
		static char tx[2 * 64 + 2], rx[2 * 512 + 2];
		int end, start;
		if (sscanf (v, "%u %u %u %u %u %d %d %129s %1025s", &a[0], &a[1], &a[2], &a[3], &a[4], &end, &start, tx, rx) == 9)
		{
			const int ch = key[4] - '0';
			nx.uart[ch].msb = (uint8_t) (a[0] & 7); nx.uart[ch].lsb = (uint16_t) (a[1] & 0x3FFF);
			nx.uart[ch].frame = (uint8_t) a[2]; nx.uart[ch].busy = a[3]; nx.uart[ch].ovf = a[4];
			nx.uart[ch].end = end; nx.uart[ch].start = start;
			nx.uart[ch].tx_head = nx.uart[ch].tx_n = 0;
			for (const char *h = tx; h[0] != '-' && h[0] && h[1] && nx.uart[ch].tx_n < 64; h += 2)
			{
				unsigned b;
				if (sscanf (h, "%2x", &b) == 1) nx.uart[ch].tx[nx.uart[ch].tx_n++] = (uint8_t) b;
			}
			nx.uart[ch].rx_head = nx.uart[ch].rx_n = 0;
			for (const char *h = rx; h[0] != '-' && h[0] && h[1] && nx.uart[ch].rx_n < 512; h += 2)
			{
				unsigned b;
				if (sscanf (h, "%2x", &b) == 1) nx.uart[ch].rx[nx.uart[ch].rx_n++] = (uint8_t) b;
			}
		}
	}
	else if (strcmp (key, "ncjoy") == 0)			// the NCJOY adapter's session, its packet in hex
	{
		int t[4];
		char h[25];
		if (sscanf (v, "%u %u %u %u %d %d %d %d %24s", &a[0], &a[1], &a[2], &a[3], &t[0], &t[1], &t[2], &t[3], h) == 9
		    && strlen (h) == 24)
		{
			nx.nc.on = a[0] != 0; nx.nc.match = (uint8_t) (a[1] & 15);
			nx.nc.pos = (uint8_t) (a[2] < 12 ? a[2] : 12); nx.nc.seq = (uint8_t) a[3];
			nx.nc.next = t[0]; nx.nc.due = t[1]; nx.nc.renewed = t[2]; nx.nc.last = t[3];
			for (int k = 0; k < 12; k++)
			{
				unsigned b;
				if (sscanf (h + 2 * k, "%2x", &b) == 1) nx.nc.pkt[k] = (uint8_t) b;
			}
		}
	}
	else if (strcmp (key, "joykm") == 0)			// the joysticks' keymap: 64 cells in hex, its select, address
	{
		char h[129];
		if (sscanf (v, "%128s %u %u", h, &a[0], &a[1]) == 3 && strlen (h) == 128)
		{
			Hex (h, nx.joy_keymap, 64);
			nx.joy_km_sel = (uint8_t) (a[0] & 1);
			nx.joy_km_addr = (uint16_t) (a[1] & 0x1FF);
			s_JoyKm = true;
		}
	}
	else if (strcmp (key, "nmi") == 0 && (a[10] = 0, sscanf (v, "%u %u %u %u %u %u %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3],
						  &a[4], &a[5], &a[6], &a[7], &a[8], &a[9], &a[10]) >= 10))
	{
		nx.nmi_state = (uint8_t) (a[0] & 3); nx.nmi_press = (uint8_t) a[1]; nx.nmi_mf = a[2]; nx.nmi_dm = a[3];
		nx.nmi_pend_mf = a[4]; nx.nmi_pend_dm = a[5]; nx.mf_nmi_active = a[6]; nx.mf_invisible = a[7];
		nx.mf_enable = a[8]; nx.dm_button = a[9]; nx.nmi_stackless = a[10];
		s_Nmi = true;
	}
	else if (strcmp (key, "dac") == 0 && sscanf (v, "%u %u %u %u", &a[0], &a[1], &a[2], &a[3]) == 4)
	{							// the DACs' channels A-D
		for (int ch = 0; ch < 4; ch++) nx.dac[ch] = (uint8_t) a[ch];
		s_Dac = true;
	}
	else if (strcmp (key, "wz") == 0 && sscanf (v, "%x %u", &a[0], &a[1]) == 2)	// MEMPTR, Q (the last instruction wrote F)
	{
		s_Wz = (uint16_t) a[0]; s_Q = a[1] != 0;
	}
	else if (strcmp (key, "fe") == 0 && sscanf (v, "%u %u", &a[0], &a[1]) == 2)	// the ULA's EAR and MIC latches
	{
		nx.port_fe = (uint8_t) ((nx.port_fe & 0x07) | (a[0] ? 0x10 : 0) | (a[1] ? 0x08 : 0));
	}
	else if (strcmp (key, "copper") == 0)			// 1,024 words, little-endian (jnext's array as bytes)
	{
		static uint8_t raw[2048];
		Hex (v, raw, sizeof raw);
		for (int i = 0; i < 1024; i++) nx.copper[i] = (uint16_t) (raw[2 * i] | (raw[2 * i + 1] << 8));
		nx_copper_changed ();
	}
	else if (strcmp (key, "cu") == 0
		 && sscanf (v, "%u %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) == 6)
	{
		nx.cu_pc = (uint16_t) a[0]; nx.cu_waddr = (uint16_t) a[1]; nx.cu_mode = (uint8_t) a[2];
		nx.cu_last_mode = (uint8_t) a[3]; nx.cu_stored = (uint8_t) a[4]; nx.cu_move_pending = a[5];
	}
	else if (strcmp (key, "dma") == 0
		 && sscanf (v, "%u %u %u %u %u %u %u %u %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5],
			    &a[6], &a[7], &a[8], &a[9], &a[10], &a[11], &a[12]) == 13)
	{
		nx.dma.a = (uint16_t) a[0]; nx.dma.b = (uint16_t) a[1]; nx.dma.len = (uint16_t) a[2];
		nx.dma.a_to_b = a[3]; nx.dma.a_io = a[4]; nx.dma.b_io = a[5];
		nx.dma.a_mode = (uint8_t) a[6]; nx.dma.b_mode = (uint8_t) a[7];
		nx.dma.a_timing = (uint8_t) a[8]; nx.dma.b_timing = (uint8_t) a[9]; nx.dma.mode = (uint8_t) a[10];
		nx.dma.ca = (uint16_t) a[11]; nx.dma.cb = (uint16_t) a[12];
	}
	else if (strcmp (key, "palport") == 0 && sscanf (v, "%u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5)
	{
		nx.pal_index = (uint8_t) a[0]; nx.pal_target = (uint8_t) a[1]; nx.pal_no_inc = a[2];
		nx.pal_9first = a[3]; nx.pal_9byte = (uint8_t) a[4];
	}
	else if (strcmp (key, "sprport") == 0 && (n = sscanf (v, "%u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4])) >= 4)
	{
		nx.spr_slot = (uint8_t) a[0]; nx.spr_byte = (uint8_t) a[1]; nx.spr_nr_slot = (uint8_t) a[2];
		nx.spr_pat_addr = (uint16_t) a[3];
		nx.spr_pat_msb = n == 5 ? (uint8_t) (a[4] & 1) : (uint8_t) ((a[3] >> 7) & 1);	// older states: the address's
	}
	else if (strcmp (key, "clipidx") == 0 && sscanf (v, "%u %u %u %u", &a[0], &a[1], &a[2], &a[3]) == 4)
	{
		for (int k = 0; k < 4; k++) nx.clip_idx[k] = (uint8_t) (a[k] & 3);
	}
	else if (strcmp (key, "lineint") == 0 && sscanf (v, "%u %u %u", &a[0], &a[1], &a[2]) == 3)
	{
		nx.line_int_on = a[0]; nx.line_int_target = (uint16_t) a[1]; nx.ula_int_off = a[2];
	}
	else if (strcmp (key, "flash") == 0 && sscanf (v, "%u", &a[0]) == 1)
	{
		nx.flash_count = (uint8_t) a[0];
	}
	else if (strcmp (key, "ay") == 0
		 && sscanf (v, "%u %u %u %u %63s %63s %63s", &a[0], &a[1], &a[2], &a[3], h0, h1, h2) == 7)
	{
		nx.ay_chip = (uint8_t) (a[0] % 3);
		for (int k = 0; k < 3; k++) nx.ay_sel[k] = (uint8_t) a[1 + k];
		Hex (h0, nx.ay[0], 16); Hex (h1, nx.ay[1], 16); Hex (h2, nx.ay[2], 16);
	}
	else if (strcmp (key, "keys") == 0)
	{
		Hex (v, nx.keys, 8);
		memcpy (nx.keys_seen, nx.keys, sizeof nx.keys_seen);	// as at the frame's end it was saved at
	}
	else if (strcmp (key, "hold") == 0 && sscanf (v, "%u %u", &a[0], &a[1]) == 2)
	{
		nx.hold_frames = a[0]; nx.cpu_parked = a[1];
	}
	else if (strcmp (key, "divmmc") == 0 && sscanf (v, "%u %u %u %u", &a[0], &a[1], &a[2], &a[3]) == 4)
	{
		nx.dm_ctl = (uint8_t) a[0]; nx.dm_hold = a[1]; nx.dm_map = a[2]; nx.p3_special_old = a[3];
	}
	else if (strcmp (key, "mouse") == 0 && sscanf (v, "%u %u %u %u", &a[0], &a[1], &a[2], &a[3]) == 4)
	{
		nx.mouse_x = (uint8_t) a[0]; nx.mouse_y = (uint8_t) a[1];
		nx.mouse_buttons = (uint8_t) a[2]; nx.mouse_wheel = (uint8_t) a[3];
	}
	else if (strcmp (key, "comp") == 0 && sscanf (v, "%u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5)
	{
		nx.prio = (uint8_t) a[0]; nx.blend = (uint8_t) a[1]; nx.fallback = (uint8_t) a[2];
		nx.transp_rgb = (uint8_t) a[3]; nx.stencil = a[4];
	}
}

// state.txt's lines into the machine (text: NUL-terminated, changed in place)
static void ParseText (char *text)
{
	s_Wz = 0; s_Q = false; s_Im2 = false; s_Ctc = false; s_DmaRd = false; s_DmaT = false; s_DmaD = false; s_Dac = false; s_Im2T = false; s_JoyKm = false; s_Nmi = false; s_Uart = false;
	nx_ncjoy_reset ();					// a state without its line: no session
	uint16_t regs[12] = {0};
	uint8_t irq[6] = {0};
	memset (nx.keys, 0xFF, sizeof nx.keys);
	memset (nx.keys_seen, 0xFF, sizeof nx.keys_seen);
	memset (nx.pal_prio, 0, sizeof nx.pal_prio);			// a state without the lines: none
	memcpy (nx.ext_keys_seen, nx.ext_keys, sizeof nx.ext_keys_seen);
	nx.hold_frames = 0;
	nx.cpu_parked = false;
	nx.mtype = nx.nr03_type = NX_MT_PLUS3;			// a state before these lines: NextZXOS's (+3) or a 48K's
	nx.boot_rom_on = nx.config_mode = nx.dt_lock = false;
	nx.nr04_bank = 0;
	nx.reset_type = 1;
	for (char *line = text; line != NULL && *line != '\0'; )
	{
		char *next = strchr (line, '\n');
		if (next != NULL)
		{
			*next++ = '\0';
		}
		char key[32];
		if (line[0] != '#' && sscanf (line, "%31s", key) == 1)
		{
			ParseLine (line, key, regs, irq);
		}
		line = next;
	}
	if (!s_Im2)						// a state from before the IM2 controller: NR 0xC0 as
	{							// written, every device in S_0
		nx.im2_c0 = nx.nr[0xC0] & 0xE9;
		nx.im2_dev[NX_IM2_LINE] = nx.im2_dev[NX_IM2_ULA] = 0;
		nx.im2_status = 0;
		nx.c4_expbus = true;
	}
	if (!s_Ctc)						// before the CTC: every channel reset
	{
		nx_ctc_reset ();
		for (int ch = 0; ch < 4; ch++) nx.im2_dev[NX_IM2_CTC0 + ch] = 0;
		nx.im2_ctc_status = 0;
	}
	if (!s_DmaT)						// before the timed DMA: idle, as each transfer was
	{
		nx.dma.active = nx.dma.waiting = nx.dma.restart = false;
		nx.dma.presc = 0;
		nx.dma.gate = 0;
	}
	if (!s_DmaD)						// before the delay: granted, the latch refreshed
	{
		nx.dma.start = nx.dma.delay = nx.dma.delay_prev = nx.dma.int_later = nx.dma.zilog = false;
		nx.dma.cpu = true;
	}
	if (!s_Im2T)						// before the line's timing: a request in S_REQ taken
	{							// at once
		memset (nx.im2_te, 0, sizeof nx.im2_te);
		memset (nx.im2_from, 0, sizeof nx.im2_from);
	}
	if (!s_Dac) memset (nx.dac, 0x80, sizeof nx.dac);
	if (!s_Uart)						// before the UARTs: as a hard reset leaves them
	{
		nx.uart_sel = 0;
		nx.im2_uart_status = 0;
		for (int d = NX_IM2_U0RX; d <= NX_IM2_U1TX; d++) nx.im2_dev[d] = 0;
		for (int ch = 0; ch < 2; ch++)
		{
			nx.uart[ch].msb = 0; nx.uart[ch].lsb = 243; nx.uart[ch].frame = 0x18;
			nx.uart[ch].rx_head = nx.uart[ch].rx_n = 0; nx.uart[ch].tx_head = nx.uart[ch].tx_n = 0;
			nx.uart[ch].busy = nx.uart[ch].ovf = false; nx.uart[ch].start = INT32_MAX;
		}
	}
	if (!s_Nmi)						// before the NMI: idle, the Multiface invisible
	{
		nx.nmi_state = NX_NMI_IDLE; nx.nmi_press = 0; nx.nmi_mf = nx.nmi_dm = nx.nmi_pend_mf = nx.nmi_pend_dm = false;
		nx.mf_nmi_active = nx.mf_enable = nx.dm_button = nx.nmi_stackless = false; nx.mf_invisible = true;
	}
	if (!s_JoyKm) nx_joy_keymap_reset ();			// before the keymap: the COE's
	if (!s_DmaRd)
	{
		nx.dma.count = 0; nx.dma.rd_mask = 0x7F; nx.dma.rd_seq = 0; nx.dma.eob = nx.dma.one = false;
	}
	nx_palette_all ();
	nx.spr_dirty = true;
	nx_set_cpu_regs (regs, irq[0], irq[1], irq[2], irq[3], irq[4], irq[5]);
	nx_set_cpu_wz (s_Wz, s_Q);
	nx_machine_init ();
}

static int Memories (void)
{
	if (nx.ram == NULL && (nx.ram = (uint8_t *) calloc (1, NX_RAM_BYTES)) == NULL)
	{
		return -1;
	}
	return 0;
}

int nx_load_state (const char *dir)
{
	if (Memories () != 0)
	{
		return -1;
	}
	if (   ReadFile (dir, "ram.bin", nx.ram, NX_RAM_BYTES) != 0
	    || ReadFile (dir, "bram5.bin", nx.bram5, sizeof nx.bram5) != 0
	    || ReadFile (dir, "bram7.bin", nx.bram7, sizeof nx.bram7) != 0
	    || ReadFile (dir, "patterns.bin", nx.spr_pat, sizeof nx.spr_pat) != 0)
	{
		return -2;
	}
	memset (nx.rom, 0xFF, sizeof nx.rom);
	ReadFile (dir, "rom.bin", nx.rom, sizeof nx.rom);	// optional: a machine ROM apart from SRAM (jns2nx --roms)
	char path[256];
	snprintf (path, sizeof path, "%s/state.txt", dir);
	FILE *f = fopen (path, "rb");
	if (f == NULL)
	{
		return -3;
	}
	static char text[65536];
	const size_t n = fread (text, 1, sizeof text - 1, f);
	fclose (f);
	text[n] = '\0';
	ParseText (text);
	return 0;
}

int nx_load_nxs (const uint8_t *data, size_t size)
{
	const size_t head = 8, mem = NX_RAM_BYTES + sizeof nx.bram5 + sizeof nx.bram7 + sizeof nx.spr_pat;
	if (size < head + mem || memcmp (data, "NXS1", 4) != 0)
	{
		return -4;
	}
	const size_t text_len = (size_t) data[4] | ((size_t) data[5] << 8) | ((size_t) data[6] << 16)
				| ((size_t) data[7] << 24);
	static char text[65536];
	if (size < head + mem + text_len || text_len >= sizeof text || Memories () != 0)
	{
		return -5;
	}
	const uint8_t *p = data + head;
	memcpy (nx.ram, p, NX_RAM_BYTES);			p += NX_RAM_BYTES;
	memcpy (nx.bram5, p, sizeof nx.bram5);			p += sizeof nx.bram5;
	memcpy (nx.bram7, p, sizeof nx.bram7);			p += sizeof nx.bram7;
	memcpy (nx.spr_pat, p, sizeof nx.spr_pat);		p += sizeof nx.spr_pat;
	memcpy (text, p, text_len);
	text[text_len] = '\0';
	p += text_len;
	memset (nx.rom, 0xFF, sizeof nx.rom);			// optional, after the text: a machine ROM apart from SRAM
	if ((size_t) (data + size - p) >= sizeof nx.rom) memcpy (nx.rom, p, sizeof nx.rom);
	ParseText (text);
	return 0;
}

// ---- the writer: the running machine as an .nxs, the lines above as nx_load_nxs reads them

static char s_Out[65536];
static size_t s_OutLen;

static void Put (const char *fmt, ...) __attribute__ ((format (printf, 1, 2)));
static void Put (const char *fmt, ...)
{
	va_list ap;
	va_start (ap, fmt);
	const int n = vsnprintf (s_Out + s_OutLen, sizeof s_Out - s_OutLen, fmt, ap);
	va_end (ap);
	if (n > 0) s_OutLen += (size_t) n < sizeof s_Out - s_OutLen ? (size_t) n : sizeof s_Out - s_OutLen - 1;
}

static void PutHex (const char *key, const uint8_t *p, size_t n)
{
	Put ("%s ", key);
	for (size_t i = 0; i < n; i++) Put ("%02x", p[i]);
	Put ("\n");
}

static void PutPalette (const char *key, int kind)
{
	uint8_t raw[1024];
	for (int i = 0; i < 512; i++)
	{
		const uint16_t v = nx.pal[kind][i >> 8][i & 0xFF];
		raw[2 * i] = (uint8_t) v;
		raw[2 * i + 1] = (uint8_t) (v >> 8);
	}
	PutHex (key, raw, sizeof raw);
}

static void PutClip (const char *key, const nx_clip_t *c)
{
	Put ("%s %u %u %u %u\n", key, c->x1, c->x2, c->y1, c->y2);
}

static void StateText (const char *made)
{
	s_OutLen = 0;
	uint16_t r[12], wz;
	uint8_t halted, i, rr, im;
	bool iff1, iff2, q;
	nx_get_cpu_regs (r, &halted);
	nx_get_cpu_ir (&i, &rr);
	nx_get_cpu_int (&im, &iff1, &iff2);
	nx_get_cpu_wz (&wz, &q);
	Put ("# the running machine, by components/metalnext/nx_state.c's nx_save_nxs\n");
	if (made != NULL) Put ("made %s\n", made);
	Put ("regs");
	for (int k = 0; k < 12; k++) Put (" %04x", r[k]);
	Put ("\nirq %02x %02x %u %u %u %u\n", i, rr, im, iff1, iff2, halted);
	Put ("wz %04x %u\n", wz, q);
	Put ("clock %u %u\n", nx.div, nx.mc);
	Put ("machine %u %u\n", nx.timing, nx.hz60);
	Put ("mtype %u %u\n", nx.mtype, nx.nr03_type);
	Put ("boot %u %u %u %u %u\n", nx.boot_rom_on, nx.config_mode, nx.nr04_bank, nx.dt_lock, nx.reset_type);
	Put ("ports %u %u %u %u %u %u %u\n", nx.port_7ffd, nx.port_1ffd, nx.port_dffd, nx.port_123b, nx.port_ff, nx.nr_sel,
	     nx.l2_map_offset);
	Put ("fe %u %u\n", (nx.port_fe & 0x10) != 0, (nx.port_fe & 0x08) != 0);
	Put ("im2 %02x %u %u %u %u %u\n", nx.im2_c0, nx.im2_dev[NX_IM2_LINE], nx.im2_dev[NX_IM2_ULA], 0u,
	     nx.im2_status, nx.c4_expbus);
	Put ("ctc %u %u %u %u %u", nx.ctc_mc, nx.ctc_trg[0], nx.ctc_trg[1], nx.ctc_trg[2], nx.ctc_trg[3]);
	for (int ch = 0; ch < 4; ch++)
	{
		Put (" %u %u %u %u %u", nx.ctc[ch].ctrl, nx.ctc[ch].tc, nx.ctc[ch].counter, nx.ctc[ch].prescaler, nx.ctc[ch].state);
	}
	Put (" %u %u %u %u %u %u\n", nx.im2_dev[NX_IM2_CTC0], nx.im2_dev[NX_IM2_CTC0 + 1], nx.im2_dev[NX_IM2_CTC0 + 2],
	     nx.im2_dev[NX_IM2_CTC0 + 3], 0u, nx.im2_ctc_status);
	Put ("dmard %u %u %u %u %u\n", nx.dma.count, nx.dma.rd_mask, nx.dma.rd_seq, nx.dma.eob, nx.dma.one);
	Put ("dmat %u %u %u %u %u\n", nx.dma.active, nx.dma.waiting, nx.dma.restart, nx.dma.presc, nx.dma.gate);
	Put ("dmad %u %u %u %u %u %u\n", nx.dma.start, nx.dma.delay, nx.dma.delay_prev, nx.dma.cpu, nx.dma.int_later,
	     nx.dma.zilog);
	Put ("im2t");
	for (int d = 0; d < NX_IM2_DEVS; d++) Put (" %d", nx.im2_te[d]);
	for (int d = 0; d < NX_IM2_DEVS; d++) Put (" %d", nx.im2_from[d]);
	Put ("\n");
	Put ("uart %u %u %u %u %u %u\n", nx.uart_sel, nx.im2_dev[NX_IM2_U0RX], nx.im2_dev[NX_IM2_U1RX], nx.im2_dev[NX_IM2_U0TX],
	     nx.im2_dev[NX_IM2_U1TX], nx.im2_uart_status);
	for (int ch = 0; ch < 2; ch++)
	{
		Put ("uart%d %u %u %u %u %u %d %d ", ch, nx.uart[ch].msb, nx.uart[ch].lsb, nx.uart[ch].frame, nx.uart[ch].busy,
		     nx.uart[ch].ovf, nx.uart[ch].end, nx.uart[ch].start);
		if (nx.uart[ch].tx_n == 0) Put ("-");
		for (unsigned k = 0; k < nx.uart[ch].tx_n; k++) Put ("%02x", nx.uart[ch].tx[(nx.uart[ch].tx_head + k) & 63]);
		Put (" ");
		if (nx.uart[ch].rx_n == 0) Put ("-");
		for (unsigned k = 0; k < nx.uart[ch].rx_n; k++) Put ("%02x", nx.uart[ch].rx[(nx.uart[ch].rx_head + k) & 511]);
		Put ("\n");
	}
	Put ("ncjoy %u %u %u %u %d %d %d %d ", nx.nc.on, nx.nc.match, nx.nc.pos, nx.nc.seq, nx.nc.next, nx.nc.due, nx.nc.renewed,
	     nx.nc.last);
	for (int k = 0; k < 12; k++) Put ("%02x", nx.nc.pkt[k]);
	Put ("\n");
	Put ("dac %u %u %u %u\n", nx.dac[0], nx.dac[1], nx.dac[2], nx.dac[3]);
	Put ("nmi %u %u %u %u %u %u %u %u %u %u %u\n", nx.nmi_state, nx.nmi_press, nx.nmi_mf, nx.nmi_dm, nx.nmi_pend_mf, nx.nmi_pend_dm,
	     nx.mf_nmi_active, nx.mf_invisible, nx.mf_enable, nx.dm_button, nx.nmi_stackless);
	Put ("joykm ");
	for (int k = 0; k < 64; k++) Put ("%02x", nx.joy_keymap[k]);
	Put (" %u %u\n", nx.joy_km_sel, nx.joy_km_addr);
	uint8_t copper[2048];
	for (int k = 0; k < 1024; k++)
	{
		copper[2 * k] = (uint8_t) nx.copper[k];
		copper[2 * k + 1] = (uint8_t) (nx.copper[k] >> 8);
	}
	PutHex ("copper", copper, sizeof copper);
	Put ("cu %u %u %u %u %u %u\n", nx.cu_pc, nx.cu_waddr, nx.cu_mode, nx.cu_last_mode, nx.cu_stored, nx.cu_move_pending);
	Put ("dma %u %u %u %u %u %u %u %u %u %u %u %u %u\n", nx.dma.a, nx.dma.b, nx.dma.len, nx.dma.a_to_b, nx.dma.a_io,
	     nx.dma.b_io, nx.dma.a_mode, nx.dma.b_mode, nx.dma.a_timing, nx.dma.b_timing, nx.dma.mode, nx.dma.ca, nx.dma.cb);
	Put ("palport %u %u %u %u %u\n", nx.pal_index, nx.pal_target, nx.pal_no_inc, nx.pal_9first, nx.pal_9byte);
	Put ("sprport %u %u %u %u %u\n", nx.spr_slot, nx.spr_byte, nx.spr_nr_slot, nx.spr_pat_addr, nx.spr_pat_msb);
	Put ("clipidx %u %u %u %u\n", nx.clip_idx[0], nx.clip_idx[1], nx.clip_idx[2], nx.clip_idx[3]);
	Put ("lineint %u %u %u\n", nx.line_int_on, nx.line_int_target, nx.ula_int_off);
	Put ("flash %u\n", nx.flash_count);
	Put ("ay %u %u %u %u ", nx.ay_chip, nx.ay_sel[0], nx.ay_sel[1], nx.ay_sel[2]);
	for (int c = 0; c < 3; c++)
	{
		for (int k = 0; k < 16; k++) Put ("%02x", nx.ay[c][k]);
		Put (c < 2 ? " " : "\n");
	}
	static const uint8_t none[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
	PutHex ("keys", none, sizeof none);			// no key held: the host's keyboard takes over
	Put ("mouse %u %u %u %u\n", nx.mouse_x, nx.mouse_y, nx.mouse_buttons, nx.mouse_wheel);
	Put ("hold %u %u\n", nx.hold_frames, nx.cpu_parked);
	Put ("divmmc %u %u %u %u\n", nx.dm_ctl, nx.dm_hold, nx.dm_map, nx.p3_special_old);
	PutHex ("slots", nx.slot_page, 8);
	PutHex ("nr", nx.nr, 256);
	PutPalette ("pal_ula", NX_PAL_ULA);
	PutPalette ("pal_l2", NX_PAL_L2);
	PutPalette ("pal_spr", NX_PAL_SPR);
	PutPalette ("pal_tm", NX_PAL_TM);
	PutHex ("l2prio", &nx.pal_prio[NX_PAL_L2][0][0], 512);
	PutHex ("ulaprio", &nx.pal_prio[NX_PAL_ULA][0][0], 512);
	PutHex ("sprprio", &nx.pal_prio[NX_PAL_SPR][0][0], 512);
	PutHex ("tmprio", &nx.pal_prio[NX_PAL_TM][0][0], 512);
	Put ("pal_second %u %u %u %u\n", nx.pal_second[0], nx.pal_second[1], nx.pal_second[2], nx.pal_second[3]);
	Put ("l2 %u %u %u %u %u %u %u\n", nx.l2_on, nx.l2_bank, nx.l2_shadow, nx.l2_res, nx.l2_pal_off, nx.l2_sx, nx.l2_sy);
	PutClip ("l2clip", &nx.l2_clip);
	Put ("tm %u %u %u %u %u %u %u %u %c %u %c %u %u %u\n", nx.tm_on, nx.tm_80col, nx.tm_force_attr, nx.tm_text,
	     nx.tm_512, nx.tm_over_ula, nx.tm_default_attr, nx.tm_transp, (nx.tm_map_base & NX_BANK7) ? '7' : '5',
	     (unsigned) (nx.tm_map_base & ~NX_BANK7), (nx.tm_def_base & NX_BANK7) ? '7' : '5',
	     (unsigned) (nx.tm_def_base & ~NX_BANK7), nx.tm_sx, nx.tm_sy);
	PutClip ("tmclip", &nx.tm_clip);
	Put ("spr %u %u %u %u %u\n", nx.spr_on, nx.spr_over_border, nx.spr_border_clip, nx.spr_zero_on_top, nx.spr_transp);
	PutClip ("sprclip", &nx.spr_clip);
	PutHex ("sprattr", &nx.spr_attr[0][0], 640);
	Put ("mem %u\n", nx.rom_in_sram);
	Put ("ula %u %u %u %u\n", nx.ula_on, nx.flash, nx.border, nx.ula_bank7);
	PutClip ("ulaclip", &nx.ula_clip);
	Put ("comp %u %u %u %u %u\n", nx.prio, nx.blend, nx.fallback, nx.transp_rgb, nx.stencil);
}

int nx_save_nxs (const char *path, const char *made)
{
	if (nx.ram == NULL)
	{
		return -1;
	}
	StateText (made);
	if (s_OutLen >= sizeof s_Out - 1)
	{
		return -2;					// the text cut short
	}
	FILE *f = fopen (path, "wb");
	if (f == NULL)
	{
		return -3;
	}
	const uint8_t head[8] = {'N', 'X', 'S', '1', (uint8_t) s_OutLen, (uint8_t) (s_OutLen >> 8),
				 (uint8_t) (s_OutLen >> 16), (uint8_t) (s_OutLen >> 24)};
	bool ok = fwrite (head, 1, sizeof head, f) == sizeof head
		  && fwrite (nx.ram, 1, NX_RAM_BYTES, f) == NX_RAM_BYTES
		  && fwrite (nx.bram5, 1, sizeof nx.bram5, f) == sizeof nx.bram5
		  && fwrite (nx.bram7, 1, sizeof nx.bram7, f) == sizeof nx.bram7
		  && fwrite (nx.spr_pat, 1, sizeof nx.spr_pat, f) == sizeof nx.spr_pat
		  && fwrite (s_Out, 1, s_OutLen, f) == s_OutLen;
	if (ok && !nx.rom_in_sram)					// a legacy machine's ROM apart
	{
		ok = fwrite (nx.rom, 1, sizeof nx.rom, f) == sizeof nx.rom;
	}
	if (fclose (f) != 0) ok = false;
	return ok ? 0 : -4;
}

bool nx_nxs_made (const uint8_t *data, size_t size, char *out, size_t n)
{
	const size_t head = 8, mem = NX_RAM_BYTES + sizeof nx.bram5 + sizeof nx.bram7 + sizeof nx.spr_pat;
	if (n == 0 || size < head + mem || memcmp (data, "NXS1", 4) != 0)
	{
		return false;
	}
	const size_t len = (size_t) data[4] | ((size_t) data[5] << 8) | ((size_t) data[6] << 16) | ((size_t) data[7] << 24);
	if (size < head + mem + len)
	{
		return false;
	}
	const char *text = (const char *) data + head + mem, *end = text + len;
	for (const char *line = text; line < end; )
	{
		const char *eol = memchr (line, '\n', (size_t) (end - line));
		if (eol == NULL) eol = end;
		if (eol - line > 5 && memcmp (line, "made ", 5) == 0)
		{
			size_t k = (size_t) (eol - line - 5);
			if (k > n - 1) k = n - 1;
			memcpy (out, line + 5, k);
			out[k] = '\0';
			return true;
		}
		line = eol + 1;
	}
	return false;
}
