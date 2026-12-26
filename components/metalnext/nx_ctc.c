// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// A port of jnext's code (https://github.com/jorgegv/jnext, GPL-3.0-or-later), so under jnext's licence (
//LICENSES.md); the parts it follows are named below.
//
// MetalNext's CTC (the Next's four Z80 CTC channels at ports 0x183B-0x1B3B, device/ctc.vhd and ctc_chan.vhd), as
// jnext's peripheral/ctc.cpp and ctc.h (5e92871) model them, written anew in C: each channel a timer (its prescaler
// 16 or 256 edges of the 28 MHz clock, one master cycle each) or a counter of its CLK/TRG input, which is the ZC/TO
// of the channel before it (channel 3's feeds channel 0), arriving 1 edge later on a rising-edge channel, 2 on a
// falling-edge one. A time constant of 0 is 256. A timer whose constant needs no trigger starts one edge after the
// constant is written. The channels move in jumps from event to event (a timer's ZC/TO, a timer leaving its trigger
// state, a chained trigger arriving), the same edges jnext's tick_events walks; each ZC/TO is reported with the
// master cycle of its edge (nx_ctc_zc, nx_machine.c: the IM2 controller). nx.ctc_mc is the edge reached, on the
// frame's timeline (nx_ctc_rebase at the frame's end).
#include "nx.h"

#include <string.h>

enum { CTC_RESET, CTC_RESET_TC, CTC_TRIGGER, CTC_RUN, CTC_RUN_TC, CTC_TRIGGER_AUTO };	// jnext's State
enum { C_INT = 0x80, C_COUNTER = 0x40, C_P256 = 0x20, C_RISING = 0x10, C_TRIGGER = 0x08 };	// control word bits

static inline bool TimerRunning (const nx_ctc_chan_t *c)
{
	return !(c->ctrl & C_COUNTER) && (c->state == CTC_RUN || c->state == CTC_RUN_TC);
}

static inline bool LeavingTrigger (const nx_ctc_chan_t *c)
{
	return !(c->ctrl & C_COUNTER) && c->state == CTC_TRIGGER_AUTO;
}

static inline uint32_t Period (const nx_ctc_chan_t *c)
{
	return (c->ctrl & C_P256) ? 256u : 16u;
}

// RaspMetal: the period's 16 or 256 as a shift and a mask (the A53 divides slowly; NextEvent is asked
// thousands of times a frame: Next Point on the 3B+)
static inline uint32_t PeriodShift (const nx_ctc_chan_t *c)
{
	return (c->ctrl & C_P256) ? 8u : 4u;
}

static inline uint32_t EdgesToZc (const nx_ctc_chan_t *c)	// a running timer's edges to its next ZC/TO, this one counted
{
	const uint32_t p = Period (c), steps = c->counter == 0 ? 256u : c->counter;
	return p - (c->prescaler & (p - 1)) + (steps - 1) * p;
}

static void Advance (nx_ctc_chan_t *c, uint32_t n)	// n edges with no ZC/TO among them
{
	const uint32_t p = Period (c), fires = ((c->prescaler & (p - 1)) + n) >> PeriodShift (c);
	c->prescaler = (uint8_t) (c->prescaler + n);
	c->counter = (uint8_t) (c->counter - fires);
}

static bool CountStep (nx_ctc_chan_t *c)		// true at ZC/TO (the constant reloaded)
{
	c->counter--;
	if (c->counter == 0)
	{
		c->counter = c->tc;
		return true;
	}
	return false;
}

static bool Tick (nx_ctc_chan_t *c)			// one edge of a timer
{
	if (c->ctrl & C_COUNTER) return false;
	if (c->state == CTC_TRIGGER_AUTO)
	{
		c->state = CTC_RUN;
		c->prescaler = 0;
		c->counter = c->tc;
		return false;
	}
	if (c->state != CTC_RUN && c->state != CTC_RUN_TC) return false;
	c->prescaler++;
	const bool fire = (c->ctrl & C_P256) ? c->prescaler == 0 : (c->prescaler & 0x0F) == 0;
	return fire && CountStep (c);
}

static bool Trigger (nx_ctc_chan_t *c)			// an edge of CLK/TRG
{
	if (c->ctrl & C_COUNTER)
	{
		return (c->state == CTC_RUN || c->state == CTC_RUN_TC) && CountStep (c);
	}
	if (c->state == CTC_TRIGGER)
	{
		c->state = CTC_RUN;
		c->prescaler = 0;
	}
	return false;
}

static void ZcTo (int ch, uint32_t mc)			// a ZC/TO: reported, and the next channel's trigger on its way
{
	nx_ctc_zc (ch, mc);
	const int next = (ch + 1) & 3;
	nx.ctc_trg[next] = (nx.ctc[next].ctrl & C_RISING) ? 1 : 2;
}

static uint32_t NextEvent (void)			// edges to the next event, the next edge counted; ~0u idle
{
	uint32_t d = ~0u;
	for (int ch = 0; ch < 4; ch++)
	{
		const nx_ctc_chan_t *c = &nx.ctc[ch];
		if (LeavingTrigger (c)) d = 1;
		else if (TimerRunning (c))
		{
			const uint32_t e = EdgesToZc (c);
			if (e < d) d = e;
		}
		if (nx.ctc_trg[ch] != 0 && nx.ctc_trg[ch] < d) d = nx.ctc_trg[ch];
	}
	return d;
}

void nx_ctc_reset (void)
{
	memset (nx.ctc, 0, sizeof nx.ctc);
	memset (nx.ctc_trg, 0, sizeof nx.ctc_trg);
	nx.ctc_mc = nx.mc;
}

void nx_ctc_advance (uint32_t mc)			// jnext's tick_events, up to master cycle mc
{
	while (nx.ctc_mc < mc)
	{
		const uint32_t remaining = mc - nx.ctc_mc, d = NextEvent ();
		if (d == ~0u)
		{
			nx.ctc_mc = mc;
			return;
		}
		const uint32_t skip = d > remaining ? remaining : d - 1;	// edges with nothing happening
		if (skip > 0)
		{
			for (int ch = 0; ch < 4; ch++)
			{
				if (TimerRunning (&nx.ctc[ch])) Advance (&nx.ctc[ch], skip);
				if (nx.ctc_trg[ch] != 0) nx.ctc_trg[ch] = (uint8_t) (nx.ctc_trg[ch] - skip);
			}
			nx.ctc_mc += skip;
			if (d > remaining) return;
		}
		nx.ctc_mc++;					// the event's edge
		bool fired[4];
		for (int ch = 0; ch < 4; ch++) fired[ch] = Tick (&nx.ctc[ch]);
		for (int ch = 0; ch < 4; ch++)
		{
			if (nx.ctc_trg[ch] != 0 && --nx.ctc_trg[ch] == 0 && Trigger (&nx.ctc[ch])) fired[ch] = true;
		}
		for (int ch = 0; ch < 4; ch++)
		{
			if (fired[ch]) ZcTo (ch, nx.ctc_mc);
		}
	}
}

uint32_t nx_ctc_next_mc (void)				// the master cycle of the next event, ~0u idle
{
	const uint32_t d = NextEvent ();
	return d == ~0u ? ~0u : nx.ctc_mc + d;
}

uint32_t nx_ctc_next_int_mc (void)			// the next ZC/TO that can interrupt (its channel's bit 7), or
{							// sooner; ~0u none (a counter, or a channel's start: any event)
	uint32_t d = ~0u;
	for (int ch = 0; ch < 4; ch++)
	{
		const nx_ctc_chan_t *c = &nx.ctc[ch];
		if (!(c->ctrl & C_INT)) continue;
		if (TimerRunning (c))
		{
			const uint32_t e = EdgesToZc (c);
			if (e < d) d = e;
		}
		else if ((c->ctrl & C_COUNTER) || LeavingTrigger (c) || c->state == CTC_TRIGGER)
		{
			return nx_ctc_next_mc ();
		}
	}
	return d == ~0u ? ~0u : nx.ctc_mc + d;
}

void nx_ctc_write (int ch, uint8_t v, uint32_t mc)	// ctc.cpp's CtcChannel::write, at master cycle mc
{
	nx_ctc_advance (mc);
	nx_ctc_chan_t *c = &nx.ctc[ch & 3];
	if (c->state == CTC_RESET_TC || c->state == CTC_RUN_TC)	// the time constant
	{
		const bool from_reset = c->state == CTC_RESET_TC;
		c->tc = v;
		if (from_reset)
		{
			c->counter = v;
			c->prescaler = 0;
			c->state = (c->ctrl & C_COUNTER) ? CTC_RUN : (c->ctrl & C_TRIGGER) ? CTC_TRIGGER : CTC_TRIGGER_AUTO;
		}
		else
		{
			c->state = CTC_RUN;
		}
		return;
	}
	if (!(v & 1))						// a vector: the Next's IM2 controller makes its own
	{
		return;
	}
	const bool edge_changed = (v & C_RISING) != (c->ctrl & C_RISING);
	c->ctrl = v & 0xF8;
	if (v & 0x02)						// a software reset
	{
		c->state = (v & 0x04) ? CTC_RESET_TC : CTC_RESET;
		c->prescaler = 0;
		c->counter = c->tc;
		return;
	}
	if (v & 0x04)						// a time constant follows
	{
		if (c->state == CTC_RESET) c->state = CTC_RESET_TC;
		else if (c->state == CTC_RUN) c->state = CTC_RUN_TC;
		else if (c->state == CTC_TRIGGER || c->state == CTC_TRIGGER_AUTO) c->state = CTC_RESET_TC;
	}
	if (edge_changed && (c->state == CTC_TRIGGER || c->state == CTC_RUN))
	{
		if (c->state == CTC_TRIGGER) c->state = CTC_RUN;
		if (c->ctrl & C_COUNTER) CountStep (c);		// its ZC/TO unreported, as jnext's
	}
}

uint8_t nx_ctc_read (int ch, uint32_t mc)		// the down-counter
{
	nx_ctc_advance (mc);
	return nx.ctc[ch & 3].counter;
}

uint8_t nx_ctc_int_en (void)				// the channels' interrupt enables, bits 3-0 (NR 0xC5's read)
{
	uint8_t m = 0;
	for (int ch = 0; ch < 4; ch++) if (nx.ctc[ch].ctrl & C_INT) m |= (uint8_t) (1 << ch);
	return m;
}

void nx_ctc_set_int_en (uint8_t mask)			// NR 0xC5's write: control word bit 7 of each channel
{
	for (int ch = 0; ch < 4; ch++)
	{
		nx.ctc[ch].ctrl = (uint8_t) ((nx.ctc[ch].ctrl & ~C_INT) | ((mask >> ch) & 1 ? C_INT : 0));
	}
}

void nx_ctc_rebase (uint32_t mcpf)			// the frame's end: the CTC's time on the next frame's timeline
{
	nx.ctc_mc = nx.ctc_mc >= mcpf ? nx.ctc_mc - mcpf : 0;
}
