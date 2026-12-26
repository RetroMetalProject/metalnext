// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// A port of jnext's code (https://github.com/jorgegv/jnext, GPL-3.0-or-later), so under jnext's licence (
//LICENSES.md); the parts it follows are named below.
//
// MetalNext's SD card: the Next's SPI master on ports 0xE7 (chip select) and 0xEB (data), and an SD
// card in SPI mode behind it whose sectors are an image file's. The rules are jnext's (5e92871):
// peripheral/spi.cpp (the select decode; 0xEB's write exchanges a byte, its read returns the byte the last
// exchange brought and starts the next, a pipeline) and peripheral/sd_card.cpp (the commands NextZXOS's and the
// firmware's drivers send: CMD0, 1, 8, 9, 10, 12, 13, 16, 17, 18, 23, 24, 55, ACMD41, 58; responses after two
// 0xFF bytes; CRC-16/XMODEM on data blocks; SDHC's block addresses after ACMD41 with HCS). Not here: CMD25 (an
// unknown command's illegal bit, as jnext's), the second card slot, the flash and the Pi's chip selects.
#include "nx.h"

#include <stdio.h>
#include <string.h>

#define BLOCK		512u
#define RESP_MAX	24		// the longest response: CSD or CID (2 + 1 + 1 + 1 + 16 + 2)

enum { IDLE, RECEIVING_CMD, RESPONDING, SENDING_DATA, RECEIVING_DATA, WRITE_RESP, WRITE_BUSY };

// The card's storage, by sector: the image file through stdio (nx_sd_open: the PC), or the host's sectors
// (nx_sd_open_disk: on the Pi the file's clusters mapped onto our card's sectors once, rmimage, no FatFs seeks)
static nx_sd_disk_t s_Disk;
static bool s_Open, s_Writable;
static uint64_t s_Size;				// bytes
static uint8_t s_Sector[BLOCK];			// a sector read for a part of it

static struct
{
	uint8_t state;
	uint8_t cmd[6], cmd_n;
	uint8_t resp[RESP_MAX], resp_n, resp_i;
	uint8_t block[BLOCK];
	unsigned data_i, crc_n, block_len;
	uint16_t crc;
	bool token;			// a write's 0xFE start token received
	bool init, hcs, app;
	bool multi;			// CMD18 streaming
	uint64_t multi_addr;
	bool write_after_r1, busy_pending;
	uint8_t busy_left;
	uint8_t persist;		// what an idle card answers: 0x01 after CMD0, else 0xFF
} s_Sd;

static uint8_t s_Cs = 0xFF;		// the select lines as decoded: 0xFE the card
static uint8_t s_Rx;			// the byte the last exchange brought

static uint16_t Crc16 (const uint8_t *p, size_t n)	// CRC-16/XMODEM (sd_card.cpp's sd_crc16)
{
	uint16_t crc = 0;
	for (size_t i = 0; i < n; i++)
	{
		crc ^= (uint16_t) (p[i] << 8);
		for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t) ((crc << 1) ^ 0x1021) : (uint16_t) (crc << 1);
	}
	return crc;
}

static void Respond (const uint8_t *b, unsigned n, uint8_t state)
{
	memcpy (s_Sd.resp, b, n);
	s_Sd.resp_n = (uint8_t) n;
	s_Sd.resp_i = 0;
	s_Sd.state = state;
}

static void R1 (uint8_t r1)				// queue_r1: two NCR bytes, then R1
{
	const uint8_t b[3] = {0xFF, 0xFF, r1};
	Respond (b, 3, RESPONDING);
}

static uint8_t Idle (void)				// R1's idle bit
{
	return s_Sd.init ? 0x00 : 0x01;
}

static uint32_t Arg (void)
{
	return ((uint32_t) s_Sd.cmd[1] << 24) | ((uint32_t) s_Sd.cmd[2] << 16) | ((uint32_t) s_Sd.cmd[3] << 8) | s_Sd.cmd[4];
}

static uint64_t Addr (void)				// SDHC: block addresses (after ACMD41 with HCS)
{
	return s_Sd.hcs ? (uint64_t) Arg () * BLOCK : Arg ();
}

static bool Crosses (uint64_t a)
{
	return !s_Sd.hcs && s_Sd.block_len != 0 && a / BLOCK != (a + s_Sd.block_len - 1) / BLOCK;
}

// RaspMetal: a CMD18 stream's sectors read ahead, AHEAD at a time, in one read of
// the host's storage: on the 3B+ a read of the Pi's card costs about a third of a millisecond whatever its length up to a
// few KB, and Atic Atac streams six sectors a frame (1.8-2.2 ms a frame read one by one) from three places in its file
// at once, so SLOTS runs are held, the one used longest ago given to a new stream. A sector held is served to any read;
// any write, opening or closing drops them all
#define AHEAD		16
#define SLOTS		4
static struct { uint64_t first; unsigned n; uint32_t used; } s_Slot[SLOTS];	// n 0: empty
static uint8_t s_SlotData[SLOTS][AHEAD * BLOCK];
static uint32_t s_SlotClock;

static void AheadDrop (void)
{
	for (int i = 0; i < SLOTS; i++) s_Slot[i].n = 0;
}

static bool ReadSector (uint64_t sector, uint8_t *buf, bool stream)
{
	int old = 0;
	for (int i = 0; i < SLOTS; i++)
	{
		if (s_Slot[i].n != 0 && sector >= s_Slot[i].first && sector - s_Slot[i].first < s_Slot[i].n)
		{
			memcpy (buf, s_SlotData[i] + (size_t) (sector - s_Slot[i].first) * BLOCK, BLOCK);
			s_Slot[i].used = ++s_SlotClock;
			return true;
		}
		if (s_Slot[i].n == 0 || (s_Slot[old].n != 0 && s_Slot[i].used < s_Slot[old].used)) old = i;
	}
	if (stream && s_Disk.read_n != NULL)
	{
		const uint64_t total = s_Size / BLOCK;
		const unsigned n = sector >= total ? 0 : total - sector < AHEAD ? (unsigned) (total - sector) : AHEAD;
		s_Slot[old].n = 0;
		if (n > 1 && s_Disk.read_n (s_Disk.ctx, sector, s_SlotData[old], n))
		{
			s_Slot[old].first = sector;
			s_Slot[old].n = n;
			s_Slot[old].used = ++s_SlotClock;
			memcpy (buf, s_SlotData[old], BLOCK);
			return true;
		}
	}
	return s_Disk.read (s_Disk.ctx, sector, buf);
}

// block_len bytes at a, within one sector (Crosses refused the rest); stream: CMD18's (read ahead)
static bool LoadBlock (uint64_t a, bool stream)
{
	if (a > s_Size || s_Sd.block_len > s_Size - a || a % BLOCK + s_Sd.block_len > BLOCK)
	{
		return false;
	}
	if (a % BLOCK == 0 && s_Sd.block_len == BLOCK)
	{
		return ReadSector (a / BLOCK, s_Sd.block, stream);
	}
	if (!ReadSector (a / BLOCK, s_Sector, stream))
	{
		return false;
	}
	memcpy (s_Sd.block, s_Sector + a % BLOCK, s_Sd.block_len);
	return true;
}

static bool StoreBlock (uint64_t a)			// the 512 bytes at a: a byte address may split them over two sectors
{
	AheadDrop ();					// RaspMetal: the sectors read ahead dropped
	if (a % BLOCK == 0)
	{
		return s_Disk.write (s_Disk.ctx, a / BLOCK, s_Sd.block);
	}
	const unsigned o = (unsigned) (a % BLOCK);
	for (int i = 0; i < 2; i++)
	{
		const uint64_t sector = a / BLOCK + (uint64_t) i;
		if (!s_Disk.read (s_Disk.ctx, sector, s_Sector)) return false;
		if (i == 0) memcpy (s_Sector + o, s_Sd.block, BLOCK - o);
		else memcpy (s_Sector, s_Sd.block + BLOCK - o, o);
		if (!s_Disk.write (s_Disk.ctx, sector, s_Sector)) return false;
	}
	return true;
}

static void StartData (uint64_t a, bool multi)		// CMD17, CMD18: R1, a gap, the start token, then the block
{
	if (!s_Sd.init) { R1 (0x01); return; }
	if (Crosses (a)) { R1 (0x20); return; }
	if (!LoadBlock (a, multi))
	{
		const uint8_t b[4] = {0xFF, 0xFF, 0x40, 0x08};		// out of range: R1, the data error token
		Respond (b, 4, RESPONDING);
		return;
	}
	const uint8_t b[5] = {0xFF, 0xFF, 0x00, 0xFF, 0xFE};
	Respond (b, 5, SENDING_DATA);
	s_Sd.data_i = 0;
	s_Sd.crc_n = 0;
	s_Sd.crc = Crc16 (s_Sd.block, s_Sd.block_len);
	s_Sd.multi = multi;
	s_Sd.multi_addr = a + s_Sd.block_len;
}

static void Register (const uint8_t r[16])		// CMD9, CMD10: R1, a gap, the token, 16 bytes, their CRC
{
	uint8_t b[RESP_MAX] = {0xFF, 0xFF, 0x00, 0xFF, 0xFE};
	memcpy (b + 5, r, 16);
	const uint16_t crc = Crc16 (r, 16);
	b[21] = (uint8_t) (crc >> 8);
	b[22] = (uint8_t) crc;
	Respond (b, 23, RESPONDING);
}

static void Csd (void)
{
	uint8_t c[16];
	if (s_Sd.hcs)						// build_csd_v2: C_SIZE in 512 KB units
	{
		uint64_t n = s_Size / (512u * 1024u);
		if (n > 0) n--;
		const uint8_t v2[16] = {0x40, 0x0E, 0x00, 0x32, 0x5B, 0x59, 0x00, (uint8_t) ((n >> 16) & 0x3F),
					(uint8_t) (n >> 8), (uint8_t) n, 0x7F, 0x80, 0x0A, 0x40, 0x00, 0x01};
		memcpy (c, v2, 16);
	}
	else							// build_csd_v1: C_SIZE and C_SIZE_MULT for 512-byte blocks
	{
		unsigned mult = 0;
		uint64_t units = 0;
		for (; mult <= 7; mult++)
		{
			units = s_Size / (1ull << (mult + 2 + 9));
			if (units <= 4096) break;
		}
		if (mult > 7) { mult = 7; units = 4096; }
		if (units == 0) units = 1;
		const unsigned cs = (unsigned) (units - 1);
		const uint8_t v1[16] = {0x00, 0x26, 0x00, 0x32, 0x5B, 0x59, (uint8_t) (0x80 | ((cs >> 10) & 3)),
					(uint8_t) (cs >> 2), (uint8_t) (((cs & 3) << 6) | (5 << 3) | 5),
					(uint8_t) ((5 << 5) | (5 << 2) | ((mult >> 1) & 3)),
					(uint8_t) (((mult & 1) << 7) | 0x40 | 0x3F), 0x80, 0x0A, 0x40, 0x00, 0x01};
		memcpy (c, v1, 16);
	}
	Register (c);
}

static void Command (void)				// process_command
{
	const uint8_t cmd = s_Sd.cmd[0] & 0x3F;
#ifdef NX_TRACE_BOOT
	fprintf (stderr, "f%u SD %s%u %08x\n", nx.frame, s_Sd.app ? "A" : "", cmd, Arg ());
#endif
	if (s_Sd.app)
	{
		s_Sd.app = false;
		if (cmd == 41)					// ACMD41: HCS latched, ready
		{
			s_Sd.hcs = Arg () & 0x40000000u;
			s_Sd.block_len = BLOCK;
			s_Sd.init = true;
			R1 (0x00);
			return;
		}
	}
	switch (cmd)
	{
	case 0:
		s_Sd.init = false;
		s_Sd.block_len = BLOCK;
		s_Sd.hcs = false;
		R1 (0x01);
		s_Sd.persist = 0x01;
		break;
	case 1:
		s_Sd.init = true;
		R1 (0x00);
		break;
	case 8:
	{
		const uint8_t b[7] = {0xFF, 0xFF, Idle (), 0x10, 0x00, 0x01, s_Sd.cmd[4]};
		Respond (b, 7, RESPONDING);
		break;
	}
	case 9:
		if (!s_Sd.init) R1 (0x01); else Csd ();
		break;
	case 10:
	{
		static const uint8_t Cid[16] = {0x03, 'S', 'D', 'J', 'N', 'E', 'X', 'T', 0x10, 0x12, 0x34, 0x56, 0x78,
						0x01, 0xA5, 0x01};
		if (!s_Sd.init) R1 (0x01); else Register (Cid);
		break;
	}
	case 12:
	{
		s_Sd.data_i = 0;
		s_Sd.crc_n = 0;
		s_Sd.multi = false;
		s_Sd.multi_addr = 0;
		const uint8_t b[10] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, Idle ()};
		Respond (b, 10, RESPONDING);
		s_Sd.persist = 0xFF;
		break;
	}
	case 13:
	{
		const uint8_t b[4] = {0xFF, 0xFF, Idle (), 0x00};
		Respond (b, 4, RESPONDING);
		break;
	}
	case 16:
	{
		const uint32_t a = Arg ();
		if (a == 0 || a > BLOCK) { R1 ((uint8_t) (Idle () | 0x40)); break; }
		if (!s_Sd.hcs) s_Sd.block_len = a;
		R1 (Idle ());
		break;
	}
	case 17: StartData (Addr (), false);				break;
	case 18: StartData (Addr (), true);				break;
	case 23: R1 (Idle ());						break;
	case 24:
	{
		const uint64_t a = Addr ();
		if (!s_Sd.init) { R1 (0x01); break; }
		if (s_Sd.block_len != BLOCK) { R1 (0x40); break; }
		if (Crosses (a)) { R1 (0x20); break; }
		if (a + BLOCK > s_Size) { R1 (0x40); break; }
		R1 (0x00);
		s_Sd.data_i = 0;
		s_Sd.crc_n = 0;
		s_Sd.token = false;
		s_Sd.write_after_r1 = true;
		break;
	}
	case 55: s_Sd.app = true; R1 (Idle ());				break;
	case 58:
	{
		const uint8_t ocr0 = s_Sd.init ? (uint8_t) (0x80 | (s_Sd.hcs ? 0x40 : 0)) : 0x00;
		const uint8_t b[7] = {0xFF, 0xFF, Idle (), ocr0, 0x7F, 0x80, 0x00};
		Respond (b, 7, RESPONDING);
		break;
	}
	default: R1 ((uint8_t) (Idle () | 0x04));			break;	// illegal command
	}
}

static void WriteBlock (void)				// a CMD24 block and its CRC received
{
	const uint64_t a = Addr ();
	bool ok = false;
	if (s_Writable && a + BLOCK <= s_Size && StoreBlock (a))
	{
		ok = true;
	}
	const uint8_t b = ok ? 0x05 : 0x0D;			// data accepted, or a write error
	Respond (&b, 1, WRITE_RESP);
	s_Sd.busy_pending = ok;
}

static uint8_t Send (void)				// the card's next byte out (sd_card.cpp's send)
{
	if (!s_Open) return 0xFF;
	switch (s_Sd.state)
	{
	case IDLE:
		return s_Sd.persist;
	case RESPONDING:
		if (s_Sd.resp_i < s_Sd.resp_n)
		{
			const uint8_t b = s_Sd.resp[s_Sd.resp_i++];
			if (s_Sd.resp_i >= s_Sd.resp_n)
			{
				s_Sd.state = s_Sd.write_after_r1 ? RECEIVING_DATA : IDLE;
				s_Sd.write_after_r1 = false;
			}
			return b;
		}
		s_Sd.state = s_Sd.write_after_r1 ? RECEIVING_DATA : IDLE;
		s_Sd.write_after_r1 = false;
		return 0xFF;
	case SENDING_DATA:
		if (s_Sd.resp_i < s_Sd.resp_n) return s_Sd.resp[s_Sd.resp_i++];
		if (s_Sd.data_i < s_Sd.block_len) return s_Sd.block[s_Sd.data_i++];
		if (s_Sd.crc_n < 2) return (uint8_t) (s_Sd.crc_n++ == 0 ? s_Sd.crc >> 8 : s_Sd.crc);
		if (s_Sd.multi)					// CMD18: the next block after one filler byte
		{
			if (!LoadBlock (s_Sd.multi_addr, true))
			{
				s_Sd.multi = false;
				s_Sd.multi_addr = 0;
				s_Sd.state = IDLE;
				return 0x08;			// the data error token: out of range
			}
			s_Sd.multi_addr += s_Sd.block_len;
			const uint8_t t = 0xFE;
			Respond (&t, 1, SENDING_DATA);
			s_Sd.data_i = 0;
			s_Sd.crc_n = 0;
			s_Sd.crc = Crc16 (s_Sd.block, s_Sd.block_len);
			return 0xFF;
		}
		s_Sd.state = IDLE;
		return 0xFF;
	case WRITE_RESP:
		if (s_Sd.resp_i < s_Sd.resp_n) return s_Sd.resp[s_Sd.resp_i++];
		if (s_Sd.busy_pending)
		{
			s_Sd.busy_pending = false;
			s_Sd.busy_left = 1;
			s_Sd.state = WRITE_BUSY;
			return 0x00;
		}
		s_Sd.state = IDLE;
		return 0xFF;
	case WRITE_BUSY:
		if (s_Sd.busy_left > 0) { s_Sd.busy_left--; return 0x00; }
		s_Sd.state = IDLE;
		return 0x01;
	default:						// receiving a command or a block
		return 0xFF;
	}
}

static uint8_t Receive (uint8_t tx)			// a byte into the card (sd_card.cpp's receive)
{
	if (!s_Open) return 0xFF;
	switch (s_Sd.state)
	{
	case IDLE:
		if ((tx & 0xC0) == 0x40)
		{
			s_Sd.cmd[0] = tx;
			s_Sd.cmd_n = 1;
			s_Sd.state = RECEIVING_CMD;
			s_Sd.persist = 0xFF;
		}
		return 0xFF;
	case RECEIVING_CMD:
		s_Sd.cmd[s_Sd.cmd_n++] = tx;
		if (s_Sd.cmd_n >= 6) Command ();
		return 0xFF;
	case RECEIVING_DATA:
		if (!s_Sd.token) { if (tx == 0xFE) s_Sd.token = true; return 0xFF; }
		if (s_Sd.data_i < BLOCK) { s_Sd.block[s_Sd.data_i++] = tx; return 0xFF; }
		if (++s_Sd.crc_n >= 2) WriteBlock ();
		return 0xFF;
	default:						// a new command aborts a response; else the response goes on
		if ((tx & 0xC0) == 0x40)
		{
			s_Sd.cmd[0] = tx;
			s_Sd.cmd_n = 1;
			s_Sd.state = RECEIVING_CMD;
			s_Sd.resp_n = s_Sd.resp_i = 0;
			s_Sd.data_i = s_Sd.crc_n = 0;
			s_Sd.token = false;
			s_Sd.persist = 0xFF;
			s_Sd.multi = false;
			s_Sd.multi_addr = 0;
			s_Sd.write_after_r1 = false;
			return 0xFF;
		}
		return Send ();
	}
}

static void Deselect (void)				// the select line released
{
	// CMD55's APP_CMD isn't the select line's (Shaeon): a card keeps it until the next command, whatever
	// the select does in between. esxDOS 0.8.9 releases it between CMD55 and ACMD41: its ACMD41 came as CMD41, an
	// illegal command, the card never ready ("Detecting Devices..." and no esxDOS). NextZXOS and the firmware hold it
	if (s_Sd.multi && s_Sd.state == SENDING_DATA)		// CMD18's stream pauses
	{
		s_Sd.cmd_n = 0;
		s_Sd.write_after_r1 = false;
		s_Sd.persist = 0xFF;
		return;
	}
	s_Sd.state = IDLE;
	s_Sd.cmd_n = 0;
	s_Sd.resp_n = s_Sd.resp_i = 0;
	s_Sd.data_i = s_Sd.crc_n = 0;
	s_Sd.token = false;
	s_Sd.multi = false;
	s_Sd.multi_addr = 0;
	s_Sd.write_after_r1 = false;
	s_Sd.persist = 0xFF;
}

static void CardReset (void)				// a card just inserted (mount)
{
	memset (&s_Sd, 0, sizeof s_Sd);
	s_Sd.block_len = BLOCK;
	s_Sd.persist = 0xFF;
}

// The stdio storage: an image file, a sector a seek and a read or write
static bool FileRead (void *ctx, uint64_t sector, uint8_t *buf)
{
	FILE *f = (FILE *) ctx;
	return fseek (f, (long) (sector * BLOCK), SEEK_SET) == 0 && fread (buf, 1, BLOCK, f) == BLOCK;
}

static bool FileReadN (void *ctx, uint64_t sector, uint8_t *buf, unsigned count)
{
	FILE *f = (FILE *) ctx;
	return fseek (f, (long) (sector * BLOCK), SEEK_SET) == 0 && fread (buf, 1, (size_t) count * BLOCK, f) == (size_t) count * BLOCK;
}

static bool FileWrite (void *ctx, uint64_t sector, const uint8_t *buf)
{
	FILE *f = (FILE *) ctx;
	if (fseek (f, (long) (sector * BLOCK), SEEK_SET) != 0 || fwrite (buf, 1, BLOCK, f) != BLOCK)
	{
		return false;
	}
	fflush (f);
	return true;
}

static void FileClose (void *ctx)
{
	fclose ((FILE *) ctx);
}

int nx_sd_open (const char *path, bool writable)
{
	nx_sd_close ();
	if (path == NULL || path[0] == '\0')
	{
		return 0;
	}
	FILE *f = fopen (path, writable ? "r+b" : "rb");
	if (f == NULL)
	{
		return -1;
	}
	fseek (f, 0, SEEK_END);
	const long size = ftell (f);
	const nx_sd_disk_t disk = {size > 0 ? (uint64_t) size / BLOCK : 0, FileRead, FileWrite, FileClose, f, FileReadN};
	return nx_sd_open_disk (&disk, writable);
}

int nx_sd_open_disk (const nx_sd_disk_t *disk, bool writable)
{
	nx_sd_close ();
	s_Disk = *disk;
	AheadDrop ();
	s_Open = true;
	s_Writable = writable;
	s_Size = disk->sectors * BLOCK;
	CardReset ();
	return 0;
}

void nx_sd_ready (void)					// RaspMetal: a card as NextZXOS's boot
{							// leaves it (ACMD41 with HCS): initialized, SDHC, 512-byte blocks
	s_Sd.init = true;
	s_Sd.hcs = true;
	s_Sd.block_len = BLOCK;
	s_Sd.persist = 0xFF;
}

void nx_sd_close (void)
{
	if (s_Open && s_Disk.close != NULL)
	{
		s_Disk.close (s_Disk.ctx);
	}
	s_Open = false;
	AheadDrop ();
	memset (&s_Disk, 0, sizeof s_Disk);
	s_Size = 0;
	CardReset ();
}

void nx_sd_reset (bool hard)				// the machine's reset: the select released; power-on also the card's
{
	if (s_Cs != 0xFF && !(s_Cs & 1))
	{
		Deselect ();
	}
	s_Cs = 0xFF;
	if (hard)
	{
		CardReset ();
		s_Rx = 0;
	}
}

void nx_spi_cs (uint8_t v)				// port 0xE7 (spi.cpp's write_cs)
{
	const uint8_t cs = (v & 3) == 2 ? 0xFE : (v & 3) == 1 ? 0xFD : 0xFF;	// card 0, card 1 (absent), none
	if (!(s_Cs & 1) && (cs & 1))
	{
		Deselect ();
	}
	s_Cs = cs;
}

void nx_spi_write (uint8_t v)				// port 0xEB's write: an exchange
{
	s_Rx = !(s_Cs & 1) ? Receive (v) : 0xFF;
}

uint8_t nx_spi_read (void)				// port 0xEB's read: the last exchange's byte, and the next exchange
{
	const uint8_t prev = s_Rx;
	s_Rx = !(s_Cs & 1) ? Send () : 0xFF;
	return prev;
}
