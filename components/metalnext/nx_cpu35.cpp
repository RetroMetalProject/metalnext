// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// Follows jnext's code in part (https://github.com/jorgegv/jnext at 5e92871, GPL-3.0-or-later), so the whole file is
// under jnext's licence. The parts that follow jnext: the ULA's memory
// contention (memory/contention.cpp) and the port reads and writes (cpu/z80_cpu.cpp).
//
// MetalNext's 3.5 MHz CPU: z80cpp (José Luis Sánchez's Z80Core in C++, components/metalnext/z80cpp, the Z80N
// added) on the Next's memory and ports, with the ULA's memory contention. z80cpp calls the machine at every bus
// cycle at FUSE's points (FUSE's 1,356 tests: the same contention points at the same T-states), so each cycle is
// delayed by jnext's rule (memory/contention.cpp, cpu/z80_cpu.cpp, from zxula.vhd 579-600 and zxnext.vhd 4481-4496):
// - only at 3.5 MHz (this core runs nowhere else), not with NR 0x08 bit 6, not in Pentagon timing;
// - a contended page by the MMU register of the cycle's slot (0xFF, the ROM: never): 48K timing bank 5 (pages 10,
//   11), 128K the odd banks, +3 banks 4-7 (pages 8-15); pages from 16 never;
// - inside the ULA's window: its own counters (hc from c_min_hactive - 12, vc from the display's first line), vc
//   below 192, hc below 256, hc(3:0) + 1 in 4..15 (+3 also 0, 1); the delay by hc(3:0), 48K/128K
//   0,0,0,6,6,5,5,4,4,3,3,2,2,1,1,0 and +3 1,0,0,7,7,6,6,5,5,4,4,3,3,2,2,1;
// - an I/O cycle's four clocks each by io_clock_tick (the port's page, then an even port, 0x7FFD in 128K timing).
// Ours, the hardware's rather than jnext's: in +3 timing only memory cycles with MREQ wait
// (zxula.vhd's o_cpu_wait_n): the internal cycles z80cpp puts on the bus (addressOnBus) and the ports don't.
// -DNX_JNEXT_P3 builds jnext's rule instead, for comparisons (the boot ROM's INIRs into bank 5 differ).
#include "nx.h"
#include "z80.h"

extern "C" {
int nx_divmmc_m1 (unsigned pc);
void nx_divmmc_m1_done (void);
void nx_divmmc_retn (void);
bool nx_int_active (void);		// nx_machine.c: the frame or line interrupt asserted now, not yet taken
void nx_int_taken (void);
uint8_t nx_int_vector (void);		// the byte on the bus at the acknowledge (the IM2 controller's vector, else 0xFF)
}

namespace {

const uint8_t Pat48[16] = {0, 0, 0, 6, 6, 5, 5, 4, 4, 3, 3, 2, 2, 1, 1, 0};
const uint8_t PatP3[16] = {1, 0, 0, 7, 7, 6, 6, 5, 5, 4, 4, 3, 3, 2, 2, 1};

inline bool Possible (void)
{
	return !(nx.nr[0x08] & 0x40) && nx.timing != NX_TIMING_PENTAGON;
}

inline bool PageContended (uint16_t a)		// zxnext.vhd's mem_contend for the slot's MMU page
{
	const uint8_t page = nx.slot_page[a >> 13];
	if (page & 0xF0) return false;
	switch (nx.timing)
	{
	case NX_TIMING_48:	return ((page >> 1) & 7) == 5;
	case NX_TIMING_128:	return page & 2;
	case NX_TIMING_PLUS3:	return page & 8;
	default:		return false;
	}
}

// The ULA's wait at this master cycle: the T-states a contended cycle starting now waits (0 outside the window)
unsigned Wait (void)
{
	uint32_t mc = nx.mc;
	if (mc >= nx.mcpf) mc %= nx.mcpf;
	const int ticks = (int) (nx.mcpl / 4);
	int h = (int) ((mc % nx.mcpl) / 4) - (int) (nx.hc_ula_zero - 1);
	if (h < 0) h += ticks;
	int v = (int) (mc / nx.mcpl) - (int) nx.min_vactive;
	if (v < 0) v += (int) nx.lpf;
	if ((h & 0x100) || (v & 0x100) || (v & 0xC0) == 0xC0) return 0;
	const int adj = ((h & 15) + 1) & 15;
	const bool p3 = nx.timing == NX_TIMING_PLUS3;
	if (!((adj & 0xC) || (p3 && (adj & 0xE) == 0))) return 0;
	return p3 ? PatP3[h & 15] : Pat48[h & 15];
}

inline void Advance (unsigned t)
{
	nx.mc += t * nx.div;
}

inline void Memory (uint16_t a, unsigned t)	// a memory cycle (MREQ) of t T-states starting now
{
	if (PageContended (a) && Possible ()) Advance (Wait ());
	Advance (t);
}

bool PortContended (uint16_t p)			// zxnext.vhd's port_contend (4496)
{
	if (!(p & 1)) return true;
	if ((nx.nr[0x85] & 1) && (p == 0xBF3B || p == 0xFF3B)) return true;
	const bool t128 = nx.timing == NX_TIMING_128, tp3 = nx.timing == NX_TIMING_PLUS3;
	return (nx.nr[0x82] & 2) && (t128 || tp3) && !(p & 0x8000) && (p & 3) == 1 && (p & 0x3000) != 0x1000
	       && (!tp3 || (p & 0x4000));
}

unsigned IoClock (unsigned k, uint16_t p)	// contention.cpp's io_clock_tick: an I/O cycle's clock k
{
	if (nx.timing == NX_TIMING_PLUS3 || !Possible ()) return 0;
	const unsigned page = PageContended (p) ? Wait () : 0;
	if (k == 0) return page;
	const bool pc = PortContended (p);
	if (k == 1) return page != 0 || !pc ? page : Wait ();
	return pc ? 0 : page;
}

// A read through the SRAM latch's pointers (nx.h): a floating slot gives the latch, the SRAM's reads load it (GH #587;
// always here, as z80cpp's reads are few beside z80emu's)
static inline uint8_t Read (uint16_t a)
{
	return *nx.lto[a >> 13] = nx.lrd[a >> 13][a & nx.lmask[a >> 13]];
}

class CNextOps : public Z80operations
{
public:
	uint8_t fetchOpcode (uint16_t a) override
	{
		Memory (a, 4);
		if (a < 0x4000 && NX_DM_ENTRY (a))
		{
			const int m = nx_divmmc_m1 (a);
			const uint8_t v = Read (a);
			if (m) nx_divmmc_m1_done ();
			return v;
		}
		return Read (a);
	}
	uint8_t peek8 (uint16_t a) override
	{
		Memory (a, 3);
		return Read (a);
	}
	void poke8 (uint16_t a, uint8_t v) override
	{
		Memory (a, 3);
		uint8_t *p = &nx.wr[a >> 13][a & 0x1FFF];
		if ((a & 0x1FFF) < 0x1B00) nx_ula_write (p, *p, nx.mc);	// a screen's bytes: drawn as the ULA fetched them
		if (nx.l2_wr[a >> 13]) nx_l2_write (p, *p, nx.mc);		// Layer 2's: as it fetched them
		if (nx.tm_wr[a >> 13]) nx_tm_write (p, *p, nx.mc);		// the tilemap's
		*p = v;
	}
	uint16_t peek16 (uint16_t a) override
	{
		const uint8_t lo = peek8 (a);
		return (uint16_t) (lo | (peek8 ((uint16_t) (a + 1)) << 8));
	}
	void poke16 (uint16_t a, RegisterPair w) override
	{
		poke8 (a, w.byte8.lo);
		poke8 ((uint16_t) (a + 1), w.byte8.hi);
	}
	uint8_t inPort (uint16_t p) override		// read in the last clock, after every wait (jnext's readport),
	{						// sampled as jnext's io_read_sample_cycle (2): two clocks in, then
		Advance (IoClock (0, p) + 1);		// (d + 1) / 2 - 1 master cycles (z80emu's NX_MC_IN)
		Advance (IoClock (1, p) + 1);
		const uint32_t sample = nx.mc + (nx.div + 1) / 2 - 1;
		Advance (IoClock (2, p) + 1);
		Advance (IoClock (3, p));
		const uint8_t v = nx_in (p, sample);
		Advance (1);
		return v;
	}
	void outPort (uint16_t p, uint8_t v) override	// written at the second clock's start (jnext's writeport)
	{
		Advance (IoClock (0, p) + 1);
		nx_out (p, v, nx.mc);
		Advance (IoClock (1, p) + 1);
		Advance (IoClock (2, p) + 1);
		Advance (IoClock (3, p) + 1);
	}
	void addressOnBus (uint16_t a, int32_t n) override
	{
#ifdef NX_JNEXT_P3						// a comparison build: +3 timing's internal cycles contended, as jnext
		if (PageContended (a) && Possible ())
#else
		if (nx.timing != NX_TIMING_PLUS3 && PageContended (a) && Possible ())
#endif
		{
			for (int32_t i = 0; i < n; i++) Advance (Wait () + 1);
		}
		else
		{
			Advance ((unsigned) n);
		}
	}
	void interruptHandlingTime (int32_t n) override
	{
		nx_int_taken ();
		Advance ((unsigned) n);
	}
	bool isActiveINT () override			{ return nx_int_active (); }
	void idle (int32_t n) override			{ Advance ((unsigned) n); }
	void nextregWrite (uint8_t reg, uint8_t v) override	{ nx_nr_mc = nx.mc + 6 * nx.div; nx_nextreg_write (reg, v); }	// at the instruction's end (its 6 idle T-states after: jnext's)
	void retnExecuted () override			{ nx_divmmc_retn (); }
	bool stacklessRetn (uint16_t &pc) override	// a stackless NMI's return: the reads' 6 T-states, no memory
	{
		unsigned a;
		if (!nx_stackless_retn (&a)) return false;
		pc = (uint16_t) a;
		nx.mc += 6u * nx.div;
		return true;
	}
	void retiExecuted () override			{ nx_im2_reti (); }
	uint8_t intVector () override			{ return nx_int_vector (); }
};

CNextOps s_Ops;
Z80 s_Cpu (&s_Ops);

}	// namespace

// The registers as nx_set_cpu_regs takes them (AF BC DE HL AF' BC' DE' HL' IX IY SP PC; PC after a HALT, as z80emu's),
// MEMPTR and Q (whether the last instruction wrote F: SCF and CCF's bits 5 and 3)
extern "C" void nx35_load (const uint16_t r[12], uint8_t i, uint8_t rr, uint8_t im, bool iff1, bool iff2, bool halted,
			   uint16_t memptr, bool q)
{
	s_Cpu.setRegAF (r[0]); s_Cpu.setRegBC (r[1]); s_Cpu.setRegDE (r[2]); s_Cpu.setRegHL (r[3]);
	s_Cpu.setRegAFx (r[4]); s_Cpu.setRegBCx (r[5]); s_Cpu.setRegDEx (r[6]); s_Cpu.setRegHLx (r[7]);
	s_Cpu.setRegIX (r[8]); s_Cpu.setRegIY (r[9]); s_Cpu.setRegSP (r[10]); s_Cpu.setRegPC (r[11]);
	s_Cpu.setRegI (i); s_Cpu.setRegR (rr);
	s_Cpu.setIM (im == 2 ? Z80::IM2 : im == 1 ? Z80::IM1 : Z80::IM0);
	s_Cpu.setIFF1 (iff1); s_Cpu.setIFF2 (iff2);
	s_Cpu.setHalted (halted);
	s_Cpu.setPendingEI (false);
	s_Cpu.setMemPtr (memptr);
	s_Cpu.setFlagQ (q);
}

extern "C" void nx35_save (uint16_t r[12], uint8_t *i, uint8_t *rr, uint8_t *im, bool *iff1, bool *iff2, bool *halted,
			   uint16_t *memptr, bool *q)
{
	r[0] = s_Cpu.getRegAF (); r[1] = s_Cpu.getRegBC (); r[2] = s_Cpu.getRegDE (); r[3] = s_Cpu.getRegHL ();
	r[4] = s_Cpu.getRegAFx (); r[5] = s_Cpu.getRegBCx (); r[6] = s_Cpu.getRegDEx (); r[7] = s_Cpu.getRegHLx ();
	r[8] = s_Cpu.getRegIX (); r[9] = s_Cpu.getRegIY (); r[10] = s_Cpu.getRegSP (); r[11] = s_Cpu.getRegPC ();
	*i = s_Cpu.getRegI ();
	*rr = s_Cpu.getRegR ();
	*im = s_Cpu.getIM () == Z80::IM2 ? 2 : s_Cpu.getIM () == Z80::IM1 ? 1 : 0;
	*iff1 = s_Cpu.isIFF1 ();
	*iff2 = s_Cpu.isIFF2 ();
	*halted = s_Cpu.isHalted ();
	*memptr = s_Cpu.getMemPtr ();
	*q = s_Cpu.isFlagQ ();
}

extern "C" void nx35_step (void)		// one opcode (a prefix and its instruction are two)
{
	s_Cpu.execute ();
}

extern "C" bool nx35_int_check (void)		// an instruction's /INT check put off while the DMA held the bus
{
	return s_Cpu.checkINT ();
}

extern "C" void nx35_nmi (void)			// the NMI's acknowledge, as jnext's fuse_z80_nmi: out of HALT (PC already
{						// past it), IFF1 off, R + 1, Q 0, 5 T-states, PC's high then low byte pushed (a
	s_Cpu.setHalted (false);		// write cycle each, contended), PC 0x0066; its return address in NR 0xC2/0xC3.
	s_Cpu.setIFF1 (false);			// No opcode fetch at the interrupted PC (jnext's; the Z80's own: not confirmed)
	const uint8_t r = s_Cpu.getRegR ();
	s_Cpu.setRegR ((uint8_t) ((r & 0x80) | ((r + 1) & 0x7F)));
	s_Cpu.setFlagQ (false);
	const uint16_t pc = s_Cpu.getRegPC ();
	nx.nr[0xC2] = (uint8_t) pc;
	nx.nr[0xC3] = (uint8_t) (pc >> 8);
	nx.nmi_stackless = (nx.im2_c0 & 8) != 0;
	uint16_t sp = s_Cpu.getRegSP ();
	if (nx.nmi_stackless)			// stackless (NR 0xC0 bit 3): the writes suppressed, SP still down 2,
	{					// the same 11 T-states (jnext's fuse_z80_nmi_stackless)
		nx.mc += 11u * nx.div;
		sp = (uint16_t) (sp - 2);
	}
	else
	{
		nx.mc += 5u * nx.div;
		s_Ops.poke8 (--sp, (uint8_t) (pc >> 8));
		s_Ops.poke8 (--sp, (uint8_t) pc);
	}
	s_Cpu.setRegSP (sp);
	s_Cpu.setRegPC (0x0066);
}

extern "C" bool nx35_mid_prefix (void)		// a prefix read, its instruction still to come
{
	return s_Cpu.getPrefixOpcode () != 0;
}

extern "C" uint8_t nx35_im (void)
{
	return s_Cpu.getIM () == Z80::IM2 ? 2 : s_Cpu.getIM () == Z80::IM1 ? 1 : 0;
}

extern "C" uint8_t nx35_r (void)			// R: its low 7 bits count the opcode fetches
{
	return s_Cpu.getRegR ();
}

extern "C" uint16_t nx35_pc (void)
{
	return s_Cpu.getRegPC ();
}
