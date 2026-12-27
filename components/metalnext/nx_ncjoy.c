// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// The NCJOY adapter on the right joystick socket: manuferhi's board for USB pads with two analog sticks, after
// its protocol (NCJOY-B4-Integration.txt, PCB B4, Pico firmware v0.3). A program gives the socket a UART (NR 0x0B) and
// sends "NCJOY" at 115,200 baud; the adapter then sends the pad's state, 12 bytes about every 10 ms, until "NCOFF" or
// 1500 ms without another "NCJOY". 0xA1 asks for a short rumble. The adapter keeps the machine's time (nx.mc), so a
// paused machine doesn't lose it. nx_machine.c's UARTs call it: a byte on the socket's pin 7 goes to nx_ncjoy_byte, the
// adapter's bytes go back through nx_uart_joy_rx. The platform sets nx.nc_pad each frame and reads nx_ncjoy_active and
// nx_ncjoy_rumble.
#include <string.h>
#include "nx.h"

#define MS		28000			// master cycles
#define BYTE_MC		2430			// a byte at 115,200 baud, 8N1
#define PACKET_MC	(10 * MS)
#define SESSION_MC	(1500 * MS)
#define GAP_MC		(30 * MS)		// a longer gap between a command's bytes drops it
#define FIRST_MC	MS			// the command's last byte to the first packet (not confirmed: the guide gives none)
#define LONG_AGO	(-2 * SESSION_MC)
#define IDLE		12			// nx.nc.pos: no packet under way

void nx_ncjoy_reset (void)			// no session; the pad's state is the platform's
{
	memset (&nx.nc, 0, sizeof nx.nc);
	nx.nc.pos = IDLE;
	nx.nc.last = LONG_AGO;
}

bool nx_ncjoy_active (void)
{
	return nx.nc.on;
}

bool nx_ncjoy_rumble (void)			// a rumble asked for since the last call
{
	const bool r = nx.nc.rumble;
	nx.nc.rumble = false;
	return r;
}

uint8_t nx_ncjoy_crc (const uint8_t *p, int n)	// CRC-8, polynomial 0x07, from 0
{
	uint8_t c = 0;
	while (n-- > 0)
	{
		c ^= *p++;
		for (int b = 0; b < 8; b++) c = (uint8_t) ((c << 1) ^ ((c & 0x80) ? 0x07 : 0));
	}
	return c;
}

static void Packet (void)
{
	uint8_t *p = nx.nc.pkt;
	p[0] = 0xA5;
	p[1] = 0x5B;
	p[2] = nx.nc.seq++;
	memcpy (p + 3, nx.nc_pad, 8);
	p[11] = nx_ncjoy_crc (p + 2, 9);
}

void nx_ncjoy_byte (uint8_t v, int32_t t)	// a byte from the machine, its last bit at t
{
	static const char Cmd[2][6] = {"NCJOY", "NCOFF"};
	if (t - nx.nc.last > GAP_MC) nx.nc.match = 0;
	nx.nc.last = t;
	if (v == 'N')				// neither command has another N
	{
		nx.nc.match = 1;
		return;
	}
	if (v == 0xA1 && nx.nc.on) nx.nc.rumble = true;
	// match: the bytes taken, bit 3 once it is NCOFF
	const int n = nx.nc.match & 7;
	int off = nx.nc.match >> 3;
	if (n == 2 && v == (uint8_t) Cmd[1][2]) off = 1;
	if (n == 0 || v != (uint8_t) Cmd[off][n])
	{
		nx.nc.match = 0;
		return;
	}
	if (n < 4)
	{
		nx.nc.match = (uint8_t) ((off << 3) | (n + 1));
		return;
	}
	nx.nc.match = 0;
	if (off)
	{
		nx.nc.on = false;		// a packet under way ends
		return;
	}
	if (!nx.nc.on) nx.nc.due = t + FIRST_MC;
	nx.nc.on = true;
	nx.nc.renewed = t;
}

int32_t nx_ncjoy_next (void)			// the next byte's arrival or packet's start; INT32_MAX: none
{
	return nx.nc.pos < IDLE ? nx.nc.next : nx.nc.on ? nx.nc.due : INT32_MAX;
}

void nx_ncjoy_to (int32_t mc)			// what the adapter sends up to master cycle mc
{
	for (int32_t t; (t = nx_ncjoy_next ()) <= mc; )
	{
		if (nx.nc.pos < IDLE)
		{
			nx_uart_joy_rx (nx.nc.pkt[nx.nc.pos++], t);
			nx.nc.next = t + BYTE_MC;
			continue;
		}
		if (t - nx.nc.renewed >= SESSION_MC)
		{
			nx.nc.on = false;
			break;
		}
		Packet ();
		nx.nc.pos = 0;
		nx.nc.next = t + BYTE_MC;
		nx.nc.due = t + PACKET_MC;
	}
}

void nx_ncjoy_rebase (int32_t frame)		// the frame's end: the times from the next one's start
{
	nx.nc.next -= frame;
	nx.nc.due -= frame;
	nx.nc.renewed -= frame;
	nx.nc.last -= frame;
	if (nx.nc.last < LONG_AGO) nx.nc.last = LONG_AGO;
	if (!nx.nc.on) nx.nc.due = nx.nc.renewed = 0;
	if (nx.nc.pos >= IDLE) nx.nc.next = 0;
}
