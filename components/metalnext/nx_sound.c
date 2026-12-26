// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// Follows jnext's code in part (https://github.com/jorgegv/jnext at 5e92871, GPL-3.0-or-later), so the whole file is
// under jnext's licence. The parts that follow jnext: the AY's envelope, tone
// and noise (audio/ay_chip.cpp) and TurboSound's stereo (turbosound.cpp). The sampling and buffers are RaspMetal's own.
//
// MetalNext's sound: TurboSound's three AYs and the beeper, rendered as the machine runs. A port write
// first renders the sound up to its master cycle (nx_sound_advance), then lands, so each register change takes
// effect where it happened; the frame's end renders the rest. The rules are jnext's (5e92871): audio/ay_chip.cpp
// (ym2149.vhd: the 1.75 MHz clock divided by 8, tone and envelope counters against period - 1, the noise at
// half that rate, the 32-step YM or 16-step AY volume tables), turbosound.cpp (the chip select and panning
// through port 0xFFFD, ABC or ACB stereo, mono per chip), mixer.cpp (EAR 512, MIC 128, the AYs' sum, the DACs'
// four channels as dac.cpp holds them: left A + B, right C + D, each sum times 4, 0x80 their rest). Not yet: the
// Pi's I2S.
#include "nx.h"

#include <string.h>

#define TICK_MC		128		// master cycles an AY step: 28 MHz / 16 (the PSG clock) / 8 (its divider)
#define SAMPLE_MC3	1750		// master cycles a 48 kHz sample, times 3 (583.33)
#define MAX_SAMPLES	1100		// a frame's at 48 kHz: 972 at 50 Hz, 1,139 at 60... (60 Hz: 815)

typedef struct
{
	uint8_t reg[16];
	uint16_t tone_cnt[3];
	bool tone_op[3];
	bool noise_div;
	uint8_t noise_cnt;
	uint32_t poly17;
	bool noise_op;
	uint16_t env_cnt;
	bool env_reset, env_inc, env_hold;
	uint8_t env_vol;
	uint8_t out[3];
} nx_ay_t;

void (*nx_ay_log) (int chip, int reg, uint8_t value, uint32_t mc);	// each AY register write that lands (nxrun's NXAYLOG)
static nx_ay_t s_Ay[3];
static uint8_t s_Pan[3] = {3, 3, 3};		// each chip's left (bit 1) and right (bit 0), port 0xFFFD's select
static uint8_t s_Sel = 0;			// the chip the CPU addresses (0-2)
static bool s_Ear, s_Mic;			// port 0xFE bits 4 and 3
static uint32_t s_NextTick;			// the next AY step's master cycle in this frame
static uint32_t s_SampleAcc;			// master cycles x 3 since the last sample
static int32_t s_SumL, s_SumR;
static unsigned s_SumN;
static int32_t s_DcL, s_DcR;			// the DC blocker's state (x 256)
static bool s_DcSet;				// from the first sample's level: no thump at the start
static int16_t s_Out[2 * MAX_SAMPLES];
static unsigned s_NOut;

static const uint8_t VolAy[16] = {0x00, 0x03, 0x04, 0x06, 0x0a, 0x0f, 0x15, 0x22,
				  0x28, 0x41, 0x5b, 0x72, 0x90, 0xb5, 0xd7, 0xff};
static const uint8_t VolYm[32] = {0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03, 0x04, 0x06, 0x07, 0x09, 0x0a, 0x0c,
				  0x0e, 0x11, 0x13, 0x17, 0x1b, 0x20, 0x25, 0x2c, 0x35, 0x3e, 0x47, 0x54, 0x66,
				  0x77, 0x88, 0xa1, 0xc0, 0xe0, 0xff};

static void StepShape (nx_ay_t *a)			// ay_chip.cpp's step_shape_
{
	const uint8_t pre = a->env_vol;
	const bool zero = ((pre >> 1) & 0x0F) == 0, ones = ((pre >> 1) & 0x0F) == 0x0F;
	const bool bot = zero && !(pre & 1), bot_p1 = zero && (pre & 1);
	const bool top_m1 = ones && !(pre & 1), top = ones && (pre & 1);
	if (!a->env_hold)
	{
		a->env_vol = (uint8_t) ((a->env_vol + (a->env_inc ? 1 : -1)) & 0x1F);
	}
	const bool inc = a->env_inc;
	const uint8_t shape = a->reg[13] & 0x0F;
	if (!(shape & 0x08))
	{
		if (!inc ? bot_p1 : top) a->env_hold = true;
	}
	else if (shape & 0x01)
	{
		if (!inc) { if ((shape & 0x02) ? bot : bot_p1) a->env_hold = true; }
		else { if ((shape & 0x02) ? top : top_m1) a->env_hold = true; }
	}
	else if (shape & 0x02)
	{
		if (!inc)
		{
			if (bot_p1) a->env_hold = true;
			if (bot) { a->env_hold = false; a->env_inc = true; }
		}
		else
		{
			if (top_m1) a->env_hold = true;
			if (top) { a->env_hold = false; a->env_inc = false; }
		}
	}
}

static void LoadEnvelope (nx_ay_t *a)
{
	a->env_cnt = 0;
	if (!(a->reg[13] & 0x04)) { a->env_vol = 31; a->env_inc = false; }
	else { a->env_vol = 0; a->env_inc = true; }
	a->env_hold = false;
	a->env_reset = false;
	StepShape (a);
}

static inline uint16_t Comp (uint16_t period)		// the counters' compare: period - 1 (0 for 0 and 1)
{
	return (period >> 1) != 0 ? (uint16_t) (period - 1) : 0;
}

static void AyStep (nx_ay_t *a, bool ym)		// one step of the divided clock (ena_div)
{
	if (a->env_reset)
	{
		LoadEnvelope (a);
	}
	for (int i = 0; i < 3; i++)
	{
		const uint16_t c = Comp ((uint16_t) (((a->reg[2 * i + 1] & 0x0F) << 8) | a->reg[2 * i]));
		if (a->tone_cnt[i] >= c) { a->tone_cnt[i] = 0; a->tone_op[i] = !a->tone_op[i]; }
		else a->tone_cnt[i]++;
	}
	const uint16_t ec = Comp ((uint16_t) ((a->reg[12] << 8) | a->reg[11]));
	if (a->env_cnt >= ec)
	{
		a->env_cnt = 0;
		StepShape (a);
	}
	else
	{
		a->env_cnt++;
	}
	const bool noise_step = a->noise_div;			// the noise at every other step
	a->noise_div = !a->noise_div;
	if (noise_step)
	{
		const uint8_t c = (uint8_t) Comp (a->reg[6] & 0x1F);
		if (a->noise_cnt >= c)
		{
			a->noise_cnt = 0;
			const uint32_t bit = ((a->poly17 & 1) ^ ((a->poly17 >> 2) & 1) ^ (a->poly17 == 0)) & 1;
			a->poly17 = (bit << 16) | (a->poly17 >> 1);
		}
		else
		{
			a->noise_cnt++;
		}
		a->noise_op = a->poly17 & 1;
	}
	for (int i = 0; i < 3; i++)
	{
		const bool on = ((a->reg[7] & (1 << i)) || a->tone_op[i]) && ((a->reg[7] & (8 << i)) || a->noise_op);
		uint8_t v = 0;
		if (on)
		{
			const uint8_t r = a->reg[8 + i];
			v = (r & 0x10) ? (a->env_vol & 0x1F) : ((r & 0x0F) ? (uint8_t) (((r & 0x0F) << 1) | 1) : 0);
		}
		a->out[i] = ym ? VolYm[v] : VolAy[v >> 1];
	}
}

// RaspMetal (Next Point on the 3B+: the AYs 2.2 ms a frame, all three silent): a chip whose three levels are
// 0 whatever its tone, noise and envelope (no volume, no envelope mode) puts out 0 at every step, so its steps are
// owed (s_Owed) and made in one go by AySkip before a register of it is written and at the frame's end: its counters
// as AyStep's would be, its output 0. A state holds only the registers (nx_sound_reset starts the counters again)
static uint32_t s_Owed[3];

static inline bool AySilent (const nx_ay_t *a)
{
	return ((a->reg[8] | a->reg[9] | a->reg[10]) & 0x1F) == 0;
}

static inline uint32_t Wraps (uint16_t *cnt, uint16_t c, uint32_t n)	// n steps of "if cnt >= c: 0, else +1": the wraps
{
	if (n == 0) return 0;
	uint32_t w = 0;
	if (*cnt > c) { *cnt = 0; w = 1; n--; }		// past a smaller compare: back to 0 at the first step
	const uint32_t t = (uint32_t) *cnt + n, p = (uint32_t) c + 1;
	*cnt = (uint16_t) (t % p);
	return w + t / p;
}

static void AySkip (nx_ay_t *a, uint32_t n)		// n AySteps of a silent chip
{
	if (n != 0 && a->env_reset)			// AyStep's first act; its output 0 here
	{
		AyStep (a, false);
		n--;
	}
	if (n == 0) return;
	for (int i = 0; i < 3; i++)
	{
		const uint16_t c = Comp ((uint16_t) (((a->reg[2 * i + 1] & 0x0F) << 8) | a->reg[2 * i]));
		if (Wraps (&a->tone_cnt[i], c, n) & 1) a->tone_op[i] = !a->tone_op[i];
	}
	uint32_t shapes = Wraps (&a->env_cnt, Comp ((uint16_t) ((a->reg[12] << 8) | a->reg[11])), n);
	while (shapes-- != 0)				// StepShape a step at a time, until its state no longer changes
	{
		const uint8_t vol = a->env_vol;
		const bool inc = a->env_inc, hold = a->env_hold;
		StepShape (a);
		if (a->env_vol == vol && a->env_inc == inc && a->env_hold == hold) break;
	}
	const uint32_t steps = a->noise_div ? (n + 1) / 2 : n / 2;	// the noise at every other step, from this one if set
	a->noise_div = a->noise_div ^ (n & 1);
	if (steps != 0)
	{
		uint16_t cnt = a->noise_cnt;
		uint32_t shifts = Wraps (&cnt, (uint8_t) Comp (a->reg[6] & 0x1F), steps);
		a->noise_cnt = (uint8_t) cnt;
		while (shifts-- != 0)
		{
			const uint32_t bit = ((a->poly17 & 1) ^ ((a->poly17 >> 2) & 1) ^ (a->poly17 == 0)) & 1;
			a->poly17 = (bit << 16) | (a->poly17 >> 1);
		}
		a->noise_op = a->poly17 & 1;
	}
	a->out[0] = a->out[1] = a->out[2] = 0;
}

static inline void AyPay (int k)			// a chip's owed steps made
{
	if (s_Owed[k] != 0)
	{
		AySkip (&s_Ay[k], s_Owed[k]);
		s_Owed[k] = 0;
	}
}

// One step of all three and the mix (turbosound.cpp's compute_chip_stereo, mixer.cpp's sum)
static inline void Step (void)
{
	const bool ym = !(nx.nr[0x06] & 1), acb = nx.nr[0x08] & 0x20, turbo = nx.nr[0x08] & 0x02;
	int32_t l = 0, r = 0;
	for (int k = 0; k < 3; k++)
	{
		if (AySilent (&s_Ay[k]))		// RaspMetal: owed; its output 0 adds nothing
		{
			s_Owed[k]++;
			continue;
		}
		AyPay (k);
		AyStep (&s_Ay[k], ym);
		if (!turbo && k != s_Sel)
		{
			continue;
		}
		const uint16_t a = s_Ay[k].out[0], b = s_Ay[k].out[1], c = s_Ay[k].out[2];
		const bool mono = (nx.nr[0x09] >> (5 + k)) & 1;
		const uint16_t left_sum = (uint16_t) (((acb || mono) ? c : b) + a);
		const uint16_t right_sum = (uint16_t) ((mono ? left_sum : c) + b);
		if (s_Pan[k] & 2) l += mono ? right_sum : left_sum;
		if (s_Pan[k] & 1) r += right_sum;
	}
	const bool excl = (nx.nr[0x06] & 0x40) && (nx.nr[0x08] & 0x10);	// the internal speaker takes the beeper
	const int32_t beep = excl ? 0 : (s_Ear ? 512 : 0) + (s_Mic ? 128 : 0);
	s_SumL += l + beep + ((nx.dac[0] + nx.dac[1]) << 2);
	s_SumR += r + beep + ((nx.dac[2] + nx.dac[3]) << 2);
	s_SumN++;
}

static void Emit (void)
{
	if (s_SumN == 0 || s_NOut >= MAX_SAMPLES)
	{
		return;
	}
	int32_t l = (s_SumL << 8) / (int32_t) s_SumN, r = (s_SumR << 8) / (int32_t) s_SumN;	// x 256
	s_SumL = s_SumR = 0;
	s_SumN = 0;
	if (!s_DcSet)
	{
		s_DcL = l;
		s_DcR = r;
		s_DcSet = true;
	}
	s_DcL += (l - s_DcL) >> 10;				// the level's slow average, taken off
	s_DcR += (r - s_DcR) >> 10;
	l = ((l - s_DcL) * 12) >> 8;				// 0-2,170 to about +-26,000
	r = ((r - s_DcR) * 12) >> 8;
	s_Out[2 * s_NOut] = (int16_t) (l > 32767 ? 32767 : l < -32768 ? -32768 : l);
	s_Out[2 * s_NOut + 1] = (int16_t) (r > 32767 ? 32767 : r < -32768 ? -32768 : r);
	s_NOut++;
}

void nx_sound_advance (uint32_t mc)
{
	while (s_NextTick <= mc)
	{
		Step ();
		s_NextTick += TICK_MC;
		s_SampleAcc += TICK_MC * 3;
		if (s_SampleAcc >= SAMPLE_MC3)
		{
			s_SampleAcc -= SAMPLE_MC3;
			Emit ();
		}
	}
}

void nx_sound_ay_select (uint8_t v, uint32_t mc)	// port 0xFFFD (turbosound.cpp's reg_addr)
{
	nx_sound_advance (mc);
	if ((nx.nr[0x08] & 0x02) && (v & 0x80) && ((v >> 2) & 7) == 7)
	{
		const uint8_t chip = (v & 3) == 2 ? 1 : (v & 3) == 1 ? 2 : 0;
		s_Pan[chip] = (v >> 5) & 3;
		s_Sel = chip;
		nx.ay_chip = chip;
	}
	else if ((v & 0xE0) == 0)
	{
		nx.ay_sel[s_Sel] = v;
	}
}

void nx_sound_ay_write (uint8_t v, uint32_t mc)		// port 0xBFFD
{
	nx_sound_advance (mc);
	AyPay (s_Sel);					// RaspMetal: its counters up to now before a register changes
	const uint8_t r = nx.ay_sel[s_Sel];
	if (r & 0x10)
	{
		return;
	}
	nx.ay[s_Sel][r & 15] = v;
	s_Ay[s_Sel].reg[r & 15] = v;
	if (nx_ay_log != 0) nx_ay_log (s_Sel, r & 15, v, mc);
	if ((r & 15) == 13)
	{
		s_Ay[s_Sel].env_reset = true;
	}
}

void nx_sound_fe (uint8_t v, uint32_t mc)		// port 0xFE's EAR and MIC
{
	nx_sound_advance (mc);
	s_Ear = (v >> 4) & 1;
	s_Mic = (v >> 3) & 1;
}

void (*nx_dac_log) (int ch, uint8_t value, uint32_t mc);
uint8_t nx_dac_src;

void nx_sound_dac (int ch, uint8_t value, uint32_t mc)	// dac.cpp's write_channel, rendered up to mc first
{
	nx_sound_advance (mc);
	nx.dac[ch & 3] = value;
	if (nx_dac_log != 0) nx_dac_log (ch & 3, value, mc);
}

void nx_sound_end_frame (void)				// at the frame's end, before its cycles are rebased
{
	nx_sound_advance (nx.mcpf - 1);
	for (int k = 0; k < 3; k++) AyPay (k);		// RaspMetal: no steps owed past a frame
	s_NextTick -= nx.mcpf;
}

const int16_t *nx_sound_take (int *n)			// the samples since the last call, stereo
{
	*n = (int) s_NOut;
	s_NOut = 0;
	return s_Out;
}

void nx_sound_reset (void)				// after a state is loaded: the registers it holds
{
	memset (s_Ay, 0, sizeof s_Ay);
	memset (s_Owed, 0, sizeof s_Owed);
	for (int k = 0; k < 3; k++)
	{
		memcpy (s_Ay[k].reg, nx.ay[k], 16);
		s_Ay[k].poly17 = 1;
		LoadEnvelope (&s_Ay[k]);
		s_Pan[k] = 3;
	}
	s_Sel = nx.ay_chip % 3;
	s_NextTick = nx.mc;
	s_SampleAcc = 0;
	s_SumL = s_SumR = 0;
	s_SumN = 0;
	s_NOut = 0;
	s_DcL = s_DcR = 0;
	s_DcSet = false;
}
