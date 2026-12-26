// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// A port of jnext's code (https://github.com/jorgegv/jnext, GPL-3.0-or-later), so under jnext's licence (
//LICENSES.md); the parts it follows are named below.
//
// MetalNext's real-time clock: the Next's I2C bus, bit-banged by the CPU on ports 0x103B (SCL) and 0x113B (SDA), and
// a DS1307 at address 0x68 on it. The rules are jnext's (5e92871, peripheral/i2c.cpp): the start and stop
// conditions (SDA falling or rising while SCL is high), the bits sampled on SCL's rising edge, the device's bits and
// acknowledges driven on its falling edge, the reads' upper seven bits high; the DS1307's 64 registers (the time in
// BCD at 0x00-0x06, control at 0x07, 56 bytes of RAM), its register pointer wrapping at 0x3F, the clock halt bit
// (0x00 bit 7) and the 12-hour bit (0x02 bit 6). As jnext's, the time registers take the host's time at each
// transaction's start (a time written by the program is read back only until then).
//
// Ours: the time comes from nx_rtc_now, the host's; with none, or none known yet, no device answers at 0x68, as a
// Next without the RTC fitted. The chip's registers are battery-backed: no reset clears them (jnext's init does).
// Not here: the Pi's I2C bridge (NR 0xA0 bit 3; jnext's lines released).
#include "nx.h"

#include <string.h>

bool (*nx_rtc_now) (struct tm *now);

enum { IDLE, ADDRESS, ACK_ADDR, DATA, ACK_DATA };

static struct					// i2c.h's I2cController
{
	uint8_t scl, sda_out, sda_in, prev_scl, prev_sda;
	uint8_t state, bit_count, shift, read_data;
	bool is_read, active;			// active: the RTC answered its address
} s_Bus = {.scl = 1, .sda_out = 1, .sda_in = 1, .prev_scl = 1, .prev_sda = 1, .read_data = 0xFF};

static struct					// i2c.h's I2cRtc
{
	uint8_t regs[64];
	uint8_t ptr;
	bool addr_set, halt, mode_12h;
} s_Rtc;

static uint8_t Bcd (int v)
{
	return (uint8_t) (((v / 10) << 4) | (v % 10));
}

static bool RtcStart (void)			// the address matched: false when there is no clock to answer
{
	struct tm t;
	if (nx_rtc_now == NULL || !nx_rtc_now (&t))
	{
		return false;
	}
	s_Rtc.addr_set = false;
	if (s_Rtc.halt)
	{
		return true;			// the oscillator stopped: the time registers stay
	}
	s_Rtc.regs[0] = Bcd (t.tm_sec % 60);
	s_Rtc.regs[1] = Bcd (t.tm_min);
	if (s_Rtc.mode_12h)
	{
		const int h12 = (t.tm_hour % 12) == 0 ? 12 : t.tm_hour % 12;
		s_Rtc.regs[2] = (uint8_t) (Bcd (h12) | 0x40 | (t.tm_hour >= 12 ? 0x20 : 0));
	}
	else
	{
		s_Rtc.regs[2] = Bcd (t.tm_hour);
	}
	s_Rtc.regs[3] = Bcd (t.tm_wday + 1);
	s_Rtc.regs[4] = Bcd (t.tm_mday);
	s_Rtc.regs[5] = Bcd (t.tm_mon + 1);
	s_Rtc.regs[6] = Bcd (t.tm_year % 100);
	return true;
}

static uint8_t RtcTransfer (uint8_t v, bool is_read)
{
	if (is_read)
	{
		const uint8_t r = s_Rtc.regs[s_Rtc.ptr];
		s_Rtc.ptr = (s_Rtc.ptr + 1) & 0x3F;
		return r;
	}
	if (!s_Rtc.addr_set)			// a write's first byte sets the pointer
	{
		s_Rtc.ptr = v & 0x3F;
		s_Rtc.addr_set = true;
		return 0;
	}
	switch (s_Rtc.ptr)
	{
	case 0x00:
		s_Rtc.halt = v & 0x80;
		s_Rtc.regs[0] = v;
		break;
	case 0x02:
		s_Rtc.mode_12h = v & 0x40;
		s_Rtc.regs[2] = v & 0x7F;
		break;
	default:
		s_Rtc.regs[s_Rtc.ptr] = v;
		break;
	}
	s_Rtc.ptr = (s_Rtc.ptr + 1) & 0x3F;
	return 0;
}

void nx_i2c_reset (void)
{
	memset (&s_Bus, 0, sizeof s_Bus);
	s_Bus.scl = s_Bus.sda_out = s_Bus.sda_in = s_Bus.prev_scl = s_Bus.prev_sda = 1;
	s_Bus.read_data = 0xFF;
}

static void SclRising (void)			// the bits sampled
{
	if (s_Bus.state != ADDRESS && s_Bus.state != DATA)
	{
		return;
	}
	s_Bus.shift = (uint8_t) ((s_Bus.shift << 1) | s_Bus.sda_out);
	if (++s_Bus.bit_count < 8)
	{
		return;
	}
	if (s_Bus.state == ADDRESS)
	{
		s_Bus.is_read = s_Bus.shift & 1;
		s_Bus.active = (s_Bus.shift >> 1) == 0x68 && RtcStart ();
		if (s_Bus.active && s_Bus.is_read)
		{
			s_Bus.read_data = RtcTransfer (0, true);
		}
		s_Bus.state = ACK_ADDR;
	}
	else
	{
		if (s_Bus.active && !s_Bus.is_read)
		{
			RtcTransfer (s_Bus.shift, false);
		}
		s_Bus.state = ACK_DATA;
	}
}

static void SclFalling (void)			// the device drives SDA
{
	switch (s_Bus.state)
	{
	case ADDRESS:
	case DATA:
		if (s_Bus.is_read && s_Bus.state == DATA)
		{
			s_Bus.sda_in = (s_Bus.read_data >> (7 - s_Bus.bit_count)) & 1;
		}
		else
		{
			s_Bus.sda_in = 1;
		}
		break;
	case ACK_ADDR:				// the first falling edge acknowledges, the second starts the data
		if (s_Bus.bit_count != 0)
		{
			s_Bus.sda_in = s_Bus.active ? 0 : 1;
			s_Bus.bit_count = 0;
		}
		else
		{
			s_Bus.state = DATA;
			s_Bus.shift = 0;
			if (s_Bus.is_read && s_Bus.active)
			{
				s_Bus.sda_in = s_Bus.read_data >> 7;
			}
		}
		break;
	case ACK_DATA:
		if (s_Bus.bit_count != 0)
		{
			s_Bus.sda_in = s_Bus.is_read ? 1 : (s_Bus.active ? 0 : 1);
			s_Bus.bit_count = 0;
		}
		else
		{
			if (s_Bus.is_read && s_Bus.active)
			{
				if (s_Bus.sda_out == 0)	// the master acknowledged: the next byte
				{
					s_Bus.read_data = RtcTransfer (0, true);
				}
				s_Bus.sda_in = s_Bus.read_data >> 7;
			}
			s_Bus.state = DATA;
			s_Bus.shift = 0;
		}
		break;
	}
}

void nx_i2c_write (bool sda, uint8_t v)
{
	if (!sda)
	{
		s_Bus.prev_scl = s_Bus.scl;
		s_Bus.scl = v & 1;
		if (s_Bus.prev_scl == 0 && s_Bus.scl == 1) SclRising ();
		else if (s_Bus.prev_scl == 1 && s_Bus.scl == 0) SclFalling ();
		return;
	}
	s_Bus.prev_sda = s_Bus.sda_out;
	s_Bus.sda_out = v & 1;
	if (s_Bus.scl == 1 && s_Bus.prev_sda == 1 && s_Bus.sda_out == 0)	// start
	{
		s_Bus.state = ADDRESS;
		s_Bus.bit_count = 0;
		s_Bus.shift = 0;
		s_Bus.active = false;
	}
	if (s_Bus.scl == 1 && s_Bus.prev_sda == 0 && s_Bus.sda_out == 1)	// stop
	{
		s_Bus.state = IDLE;
		s_Bus.active = false;
		s_Bus.sda_in = 1;
	}
}

uint8_t nx_i2c_read (bool sda)
{
	return (uint8_t) (0xFE | (sda ? (s_Bus.sda_out & s_Bus.sda_in) : s_Bus.scl));
}
