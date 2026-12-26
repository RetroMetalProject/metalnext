// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// A port of jnext's code (https://github.com/jorgegv/jnext, GPL-3.0-or-later), so under jnext's licence (
//LICENSES.md); the parts it follows are named below.
//
// MetalNext: NextZXOS brought to its Command Line by our own boot: the machine quick mode
// starts a NEX from (METALNEXT/system/base.nxs), made as jnext makes its warm start (core/emulator.cpp's
// warm_start_recipe_tick and warm_start_capture_ready, 5e92871). From power-on with the SD image the frames run as
// usual; from frame 400 (in 50 Hz frames' time: 6 units a 50 Hz frame, 5 a 60 Hz one) and once the firmware has left
// configuration mode, keys are typed as NextZXOS waits for them: SPACE while the welcome program is resident, cursor
// down and ENTER at the menu (to the Command Line), then "print;:pause 0" and ENTER. Once that statement executes
// (PAUSE 0 holds it) and the channels are the 48K ROM's with stream 2 current, the machine is the one NextZXOS's
// .nexload starts a NEX on. Keys go down at frame edges, each held 5 frames, then 4 frames with none (jnext's
// Keyboard::tick_auto_type); idle is the same PC and SP at 8 frame edges in a row with no key queued. Each step gives
// up after 400 frames' time. Unlike jnext, the RTC is the host's (jnext pins it to make its recordings repeat).
#include "nx.h"

#include <stdio.h>
#include <string.h>

#define UNITS_50	6
#define UNITS_60	5
#define T0		(400 * UNITS_50)	// nothing looked at before
#define PHASE		(400 * UNITS_50)	// a step's budget
#define CALM		8			// frames idle
#define HOLD		5			// frames a key is held
#define GAP		4			// frames with no key after one

enum { PH_COMMIT, PH_MENU, PH_DOWN, PH_ENTER, PH_STATEMENT, PH_DONE, PH_GAVE_UP };

typedef struct { int8_t r1, b1, r2, b2; } nx_auto_key_t;	// matrix keys: row 0-7, bit 0-4; r2 < 0: one key

static nx_auto_key_t s_Queue[24];
static int s_QLen, s_QPos, s_Count;
static bool s_Gap;
static int s_Phase, s_Stuck;
static uint32_t s_Units, s_PhaseStart, s_SpaceUnits;
static unsigned s_Calm, s_Frames;
static uint16_t s_LastPc, s_LastSp;
static char s_Why[96];

static void Queue (const nx_auto_key_t *keys, int n)
{
	if (s_QPos >= s_QLen)
	{
		s_QLen = s_QPos = s_Count = 0;
		s_Gap = false;
	}
	for (int i = 0; i < n && s_QLen < (int) (sizeof s_Queue / sizeof s_Queue[0]); i++) s_Queue[s_QLen++] = keys[i];
}

static bool Typing (void)
{
	return s_QPos < s_QLen;
}

static void Key (int row, int bit, bool down)
{
	if (row < 0) return;
	if (down) nx.keys[row & 7] &= (uint8_t) ~(1u << bit);
	else nx.keys[row & 7] |= (uint8_t) (1u << bit);
}

static void TickKeys (void)				// at a frame's edge
{
	if (!Typing ()) return;
	if (s_Gap)
	{
		if (++s_Count >= GAP)
		{
			s_Gap = false;
			s_Count = 0;
		}
		return;
	}
	const nx_auto_key_t *k = &s_Queue[s_QPos];
	if (s_Count == 0)
	{
		Key (k->r1, k->b1, true);
		Key (k->r2, k->b2, true);
	}
	if (++s_Count >= HOLD)
	{
		Key (k->r1, k->b1, false);
		Key (k->r2, k->b2, false);
		s_QPos++;
		s_Count = 0;
		s_Gap = true;
	}
}

// bank 5 as the 48K ROM's system variables see it (0x4000-0x7FFF)
static uint8_t B (uint16_t a)
{
	return nx_page_ptr ((uint8_t) (10 + ((a - 0x4000) >> 13)))[(a - 0x4000) & 0x1FFF];
}

static uint16_t W (uint16_t a)
{
	return (uint16_t) (B (a) | (B ((uint16_t) (a + 1)) << 8));
}

void nx_warm_begin (void)
{
	s_QLen = s_QPos = s_Count = 0;
	s_Gap = false;
	s_Phase = PH_COMMIT;
	s_Stuck = PH_COMMIT;
	s_Units = s_PhaseStart = s_SpaceUnits = 0;
	s_Calm = s_Frames = 0;
	s_LastPc = s_LastSp = 0;
	s_Why[0] = '\0';
	memset (nx.keys, 0xFF, sizeof nx.keys);
}

static void Next (int phase)
{
	s_Phase = phase;
	s_PhaseStart = s_Units;
	s_Calm = 0;
}

// jnext's warm_start_recipe_tick, after a frame
static void Recipe (void)
{
	uint16_t r[12];
	uint8_t halted;
	nx_get_cpu_regs (r, &halted);
	const bool same = r[11] == s_LastPc && r[10] == s_LastSp;
	s_LastPc = r[11];
	s_LastSp = r[10];
	if (Typing () || !same) s_Calm = 0; else s_Calm++;

	if (s_Phase == PH_COMMIT)
	{
		if (s_Units < T0) return;
		const bool loading = !nx.boot_rom_on && nx.config_mode;	// the firmware still loading
		if (loading && s_Units < T0 + PHASE) return;
		if (loading)
		{
			s_Stuck = PH_COMMIT;
			s_Phase = PH_GAVE_UP;
			return;
		}
		s_Phase = PH_MENU;
		s_PhaseStart = s_Units;
	}
	if (s_Phase == PH_DONE || s_Phase == PH_GAVE_UP) return;

	const bool prog_resident = W (0x5C53) != W (0x5C4B);	// PROG != VARS: the welcome program
	const uint8_t err = B (0x5C3A), tv = B (0x5C3C);
	const uint16_t ppc = W (0x5C45);
	const bool menu_idle = !prog_resident && err == 0x2F && ppc == 0 && tv == 0x20;
	const bool cmdline_idle = !prog_resident && err == 0x2F && ppc == 0 && tv == 0x21;
	const bool statement = err == 0xFF && ppc == 0xFFFE;
	const bool calm = s_Calm >= CALM;
	switch (s_Phase)
	{
	case PH_MENU:
		if (calm && prog_resident && (s_SpaceUnits == 0 || s_Units - s_SpaceUnits >= PHASE / 8))
		{
			static const nx_auto_key_t space[] = {{7, 0, -1, -1}};	// the welcome's SPACE=Start NextZXOS
			s_SpaceUnits = s_Units;
			Queue (space, 1);
		}
		else if (calm && menu_idle)
		{
			static const nx_auto_key_t down[] = {{4, 4, 0, 0}};	// CAPS SHIFT + 6: Browser to Command Line
			Queue (down, 1);
			Next (PH_DOWN);
		}
		break;
	case PH_DOWN:
		if (calm && menu_idle)
		{
			static const nx_auto_key_t enter[] = {{6, 0, -1, -1}};
			Queue (enter, 1);
			Next (PH_ENTER);
		}
		break;
	case PH_ENTER:
		if (calm && cmdline_idle)
		{
			static const nx_auto_key_t line[] = {		// print;:pause 0 ENTER (; and : are SYMBOL SHIFT + O, Z)
				{5, 0, -1, -1}, {2, 3, -1, -1}, {5, 2, -1, -1}, {7, 3, -1, -1}, {2, 4, -1, -1},
				{5, 1, 7, 1}, {0, 1, 7, 1}, {5, 0, -1, -1}, {1, 0, -1, -1}, {5, 3, -1, -1},
				{1, 1, -1, -1}, {2, 2, -1, -1}, {7, 0, -1, -1}, {4, 0, -1, -1}, {6, 0, -1, -1},
			};
			Queue (line, (int) (sizeof line / sizeof line[0]));
			Next (PH_STATEMENT);
		}
		break;
	case PH_STATEMENT:
		if (calm && statement) Next (PH_DONE);
		break;
	default:
		break;
	}
	if (s_Phase != PH_DONE && s_Units - s_PhaseStart > PHASE)
	{
		s_Stuck = s_Phase;
		s_Phase = PH_GAVE_UP;
	}
}

// jnext's warm_start_capture_ready: the machine .nexload expects; false with why if not
static bool CaptureReady (void)
{
	const uint16_t chans = W (0x5C4F);
	if (chans < 0x4000 || chans > 0x8000 - 10)
	{
		snprintf (s_Why, sizeof s_Why, "the channels at %04X are outside bank 5", chans);
		return false;
	}
	const uint8_t *rom3 = nx.ram + 6 * 8192;		// ROM 3 in SRAM: the K and S records at 0x15AF
	for (int i = 0; i < 10; i++)
	{
		if (B ((uint16_t) (chans + i)) != rom3[0x15AF + i])
		{
			snprintf (s_Why, sizeof s_Why, "channel %c is not the 48K ROM's", i < 5 ? 'K' : 'S');
			return false;
		}
	}
	if (W (0x5C51) != (uint16_t) (chans + W (0x5C1A) - 1))
	{
		snprintf (s_Why, sizeof s_Why, "stream 2 is not the current channel");
		return false;
	}
	if (B (0x5C3C) & 1)
	{
		snprintf (s_Why, sizeof s_Why, "output goes to the lower screen");
		return false;
	}
	if (B (0x5C3A) != 0xFF || W (0x5C45) != 0xFFFE)
	{
		snprintf (s_Why, sizeof s_Why, "no typed statement is executing");
		return false;
	}
	return true;
}

int nx_warm_step (void)
{
	if (s_Phase == PH_DONE) return NX_WARM_DONE;
	if (s_Phase == PH_GAVE_UP) return NX_WARM_FAILED;
	TickKeys ();
	nx_run_frame_to (NULL, 0, 0, 0, 0);
	int n;
	nx_sound_take (&n);					// heard by nobody
	s_Frames++;
	s_Units += nx.hz60 ? UNITS_60 : UNITS_50;
	Recipe ();
	if (s_Phase == PH_GAVE_UP)
	{
		static const char *const waiting[] = {"the firmware to leave configuration mode",
			"the welcome program or the menu to be idle", "the menu to be idle after the cursor key",
			"the Command Line to be idle", "the typed statement to execute"};
		snprintf (s_Why, sizeof s_Why, "still waiting for %s after %u frames", waiting[s_Stuck], s_Frames);
		return NX_WARM_FAILED;
	}
	if (s_Phase == PH_DONE)
	{
		if (!CaptureReady ())
		{
			s_Phase = PH_GAVE_UP;
			return NX_WARM_FAILED;
		}
		return NX_WARM_DONE;
	}
	switch (s_Phase)
	{
	case PH_COMMIT:		return NX_WARM_BOOT;
	case PH_MENU:		return W (0x5C53) != W (0x5C4B) ? NX_WARM_WELCOME : NX_WARM_MENU;
	case PH_DOWN:		return NX_WARM_MENU;
	default:		return NX_WARM_COMMAND;
	}
}

unsigned nx_warm_frames (void)
{
	return s_Frames;
}

const char *nx_warm_why (void)
{
	return s_Why;
}
