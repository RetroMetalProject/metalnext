/* SPDX-License-Identifier: GPL-3.0-or-later
/* Copyright (c) 2026 David Crespo Tascón
 *
 * z80user.h for MetalNext (z80emu's README asks a user to write this file): memory through the machine's
 * slot pointers, inline (nx.rd, nx.wr: the MMU, the ROM, Layer 2's mapping); ports through nx_in () and nx_out (),
 * given the frame's master cycle: nx_mc_base (where Z80Emulate () began) plus z80emu's own elapsed_cycles (its
 * T-states, which the macros see inside it) times the CPU's divisor. Every read (fetches, operands, data) adds
 * the slot's wait, nx.rwait: at 28 MHz one T-state for SRAM and bank 5's BRAM (zxnext.vhd:3171-3181, as jnext's
 * z80_cpu.cpp sram_wait28_read_tick); writes and ports never wait. With NX_LATCH (nx_z80latch.c: z80emu built a second
 * time, run while a slot floats) the reads keep the SRAM's port-A data latch (GH #587, nx.h).
 */
#ifndef __Z80USER_INCLUDED__
#define __Z80USER_INCLUDED__

#ifdef __cplusplus
extern "C" {
#endif

#include "nx.h"

extern unsigned nx_mc_base;

#define NX_MC_NOW	(nx_mc_base + (unsigned) elapsed_cycles * nx.div)
#define NX_MC_AFTER(t)	(NX_MC_NOW + (unsigned) (t) * nx.div)	/* t T-states on */

/* A read: the slot's pointer; in the latch build (nx_z80latch.c, run while a slot floats: GH #587) the SRAM latch's
 * pointers, the byte left in the latch or its sink (nx.h) */
#ifdef NX_LATCH
#define NX_RD(a, x)								\
{										\
	const unsigned s_ = (a) >> 13;						\
	(x) = nx.lrd[s_][(a) & nx.lmask[s_]];					\
	*nx.lto[s_] = (uint8_t) (x);						\
}
#else
#define NX_RD(a, x)	((x) = nx.rd[(a) >> 13][(a) & 0x1fff])
#endif

#define Z80_READ_BYTE(address, x)						\
{										\
	const unsigned a_ = (address) & 0xffff;					\
	NX_RD (a_, (x));							\
	elapsed_cycles += nx.rwait[a_ >> 13];					\
}

#define Z80_FETCH_BYTE(address, x)	Z80_READ_BYTE((address), (x))

/* The opcode fetch (z80emu.c's two, marked): at DivMMC's entry points, its automap decides what answers it and
 * what answers the rest of the instruction (nx_machine.c) */
int nx_divmmc_m1 (unsigned pc);
void nx_divmmc_m1_done (void);
void nx_divmmc_retn (void);

/* only the fetches NX_DM_ENTRY names (nx.h) can change DivMMC's mapping */

#define Z80_FETCH_OPCODE(address, x)						\
{										\
	const unsigned a_ = (address) & 0xffff;					\
	if (a_ < 0x4000 && NX_DM_ENTRY (a_))					\
	{									\
		const int m_ = nx_divmmc_m1 (a_);				\
		NX_RD (a_, (x));						\
		elapsed_cycles += nx.rwait[a_ >> 13];				\
		if (m_) nx_divmmc_m1_done ();					\
	}									\
	else									\
	{									\
		NX_RD (a_, (x));						\
		elapsed_cycles += nx.rwait[a_ >> 13];				\
	}									\
}

#define Z80_RETN_HOOK()		nx_divmmc_retn ()
#define Z80_STACKLESS_RETN(pc)	nx_stackless_retn (pc)	/* a stackless NMI's return */
#define Z80_RETI_HOOK()		nx_im2_reti ()		/* RETI: the IM2 controller's device in service done */

/* A block instruction's repeat inside z80emu's loop (LDIR, CPIR, INIR, OTIR and their decrementing forms): the CPU
 * fetches ED and the opcode again, each read with its slot's wait (28 MHz); in the latch build the two reads load it */
#ifdef NX_LATCH
#define Z80_REPEAT_FETCH(pc)							\
{										\
	const unsigned p2_ = ((pc) - 2) & 0xffff, p1_ = ((pc) - 1) & 0xffff;	\
	unsigned v_;								\
	NX_RD (p2_, v_);							\
	NX_RD (p1_, v_);							\
	(void) v_;								\
	elapsed_cycles += nx.rwait[p2_ >> 13] + nx.rwait[p1_ >> 13];		\
}
#else
#define Z80_REPEAT_FETCH(pc)	(elapsed_cycles += nx.rwait[(((pc) - 2) & 0xffff) >> 13] + nx.rwait[(((pc) - 1) & 0xffff) >> 13])
#endif

/* Each instruction's start (its cycles into the run) and R then, a block instruction's repeats too: the last one's,
 * for the IM2 line's timing (nx_machine.c's s_Ins) */
extern int nx_ins_e, nx_ins_r;
#define Z80_INSTRUCTION_START(e, rr)	(nx_ins_e = (e), nx_ins_r = (rr))

/* Set by a port write that must take effect between instructions (NR 0x02's reset): Z80Emulate () returns after
 * the instruction (z80emu.c's loop, marked) */
extern int nx_cpu_break;
#define Z80_BREAK		(nx_cpu_break)

/* Set by the machine for a run while a request is asserted and interrupts are off (IFF1 and IFF2 clear): an EI ends the
 * run wherever it falls (z80emu.c's EI, marked), so such a CPU needn't run an instruction at a time (2026-12-13) */
extern int nx_ei_stop;
#define Z80_EI_STOP		(nx_ei_stop)

/* IM 0/1/2: the run ends after it, as an interrupt mode decides what /INT carries (the IM2 controller's ULA
 * request is taken only in IM 2, nx_machine.c's Im2Pending): a request latched before it may be due at once, and an EI
 * inside a run no longer ends it */
#define Z80_IM_HOOK()		(nx_cpu_break = 1)

/* Before an opcode fetch at 0x0008: an esxDOS call served instead (nx_esxdos.c): the T-states, the new PC; else -1.
 * RASPMETAL: at 0x0000 too (one compare for both), quick mode's program leaving for NextZXOS's restart */
struct Z80_STATE;
int nx_esxdos_trap (struct Z80_STATE *st, int *pc);
#define Z80_TRAP_FETCH(state, ppc)	((*(ppc) & 0xFFF7) == 0 ? nx_esxdos_trap ((state), (ppc)) : -1)

#ifdef NX_LATCH
#define Z80_READ_WORD(address, x)						\
{										\
	const unsigned a_ = (address) & 0xffff, b_ = (a_ + 1) & 0xffff;		\
	unsigned lo_, hi_;							\
	NX_RD (a_, lo_);							\
	NX_RD (b_, hi_);							\
	(x) = lo_ | (hi_ << 8);							\
	elapsed_cycles += nx.rwait[a_ >> 13] + nx.rwait[b_ >> 13];		\
}
#else
#define Z80_READ_WORD(address, x)						\
{										\
	const unsigned a_ = (address) & 0xffff, b_ = (a_ + 1) & 0xffff;		\
	(x) = nx.rd[a_ >> 13][a_ & 0x1fff] | (nx.rd[b_ >> 13][b_ & 0x1fff] << 8);	\
	elapsed_cycles += nx.rwait[a_ >> 13] + nx.rwait[b_ >> 13];		\
}
#endif

#define Z80_FETCH_WORD(address, x)	Z80_READ_WORD((address), (x))

/* A write into a screen's bytes (bank 5's or 7's first page), into Layer 2's shown bitmap, or into banks 5 and 7 while
 * the tilemap is on, is logged with its write cycle's end, for the ULA's, Layer 2's or the tilemap's fetches (nx_video.c's
 * nx_ula_write, nx_l2_write, nx_tm_write) */
#define NX_ULA_LOG_AT(a, t)							\
	if (nx.ula_wr[(a) >> 13] && ((a) & 0x1fff) < 0x1b00)			\
		nx_ula_write (&nx.wr[(a) >> 13][(a) & 0x1fff], nx.wr[(a) >> 13][(a) & 0x1fff], NX_MC_NOW + (unsigned) ((t) + 3) * nx.div); \
	if (nx.l2_wr[(a) >> 13])						\
		nx_l2_write (&nx.wr[(a) >> 13][(a) & 0x1fff], nx.wr[(a) >> 13][(a) & 0x1fff], NX_MC_NOW + (unsigned) ((t) + 3) * nx.div); \
	if (nx.tm_wr[(a) >> 13])						\
		nx_tm_write (&nx.wr[(a) >> 13][(a) & 0x1fff], nx.wr[(a) >> 13][(a) & 0x1fff], NX_MC_NOW + (unsigned) ((t) + 3) * nx.div);
#define NX_ULA_LOG(a)	NX_ULA_LOG_AT ((a), 0)

/* A write whose cycle starts t T-states on (a block move's repeat: z80emu.c calls it at the repeat's start) */
#define Z80_WRITE_BYTE_AT(address, x, t)					\
{										\
	const unsigned a_ = (address) & 0xffff;					\
	NX_ULA_LOG_AT (a_, (t))							\
	nx.wr[a_ >> 13][a_ & 0x1fff] = (x) & 0xff;				\
}

#define Z80_WRITE_BYTE(address, x)	Z80_WRITE_BYTE_AT ((address), (x), 0)

#define Z80_WRITE_WORD(address, x)						\
{										\
	const unsigned a_ = (address) & 0xffff, b_ = (a_ + 1) & 0xffff;		\
	NX_ULA_LOG (a_)								\
	nx.wr[a_ >> 13][a_ & 0x1fff] = (x) & 0xff;				\
	NX_ULA_LOG_AT (b_, 3)							\
	nx.wr[b_ >> 13][b_ & 0x1fff] = ((x) >> 8) & 0xff;			\
}

#define Z80_READ_WORD_INTERRUPT(address, x)	Z80_READ_WORD((address), (x))
#define Z80_WRITE_WORD_INTERRUPT(address, x)	Z80_WRITE_WORD((address), (x))

/* A port read takes the value the port's data register holds at the I/O cycle's third clock, its falling edge (the
 * Next reloads it on CLK_CPU's falling edges: zxnext.vhd:4095-4100, 5871-5876; jnext's io_read_sample_cycle: the
 * master cycle before that edge); the cycle starts where z80emu calls it, or t T-states on (INI, INIR). A write is
 * made where z80emu calls it (its second clock), or t T-states on (OTIR) */
#define NX_MC_IN(t)	(nx_mc_base + (unsigned) (elapsed_cycles + (t) + 2) * nx.div + (nx.div + 1) / 2 - 1)

#define Z80_INPUT_BYTE_AT(port, x, t)						\
{										\
	(x) = nx_in ((port) & 0xffff, NX_MC_IN (t));				\
}

#define Z80_INPUT_BYTE(port, x)		Z80_INPUT_BYTE_AT ((port), (x), 0)

#define Z80_OUTPUT_BYTE_AT(port, x, t)						\
{										\
	nx_out ((port) & 0xffff, (x) & 0xff, NX_MC_NOW + (unsigned) (t) * nx.div);	\
}

#define Z80_OUTPUT_BYTE(port, x)	Z80_OUTPUT_BYTE_AT ((port), (x), 0)

#ifdef __cplusplus
}
#endif

#endif
