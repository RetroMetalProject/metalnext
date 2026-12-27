// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext's machine for emu_platform: the lean Next emulator's core (components/metalnext) as an
// emu_machine_t. Two modes. Quick: a "game" is a NEX program (METALNEXT/<name>.nex: loaded onto NextZXOS's
// state, METALNEXT/system/base.nxs, as .nexload does; the base made by our own boot from METALNEXT/nextzxos.img when it is
// missing or the image has changed) or a program's state (<name>.nxs, components/metalnext/tools/
// jns2nx.py's from a jnext snapshot); its esxDOS calls served from METALNEXT/ (the stand-in, writes allowed: games keep
// their progress). Full: an SD card image (<name>.img) powers the machine on from it, as a real Next with that card:
// the boot ROM (METALNEXT/system/nextboot.rom if there, else the one built in), TBBLUE.FW, NextZXOS; the image written
// as NextZXOS writes its card. The picture: the Next's 360 x 288 (its 320 x 256 window and the border a real Next's 576p
// shows), 32-bit, drawn 720 wide (each pixel two halves, the platform's half_pixels: the 640-wide modes whole;
// the platform shows the middle rows that fit, or VIDEO CROP's); 50 or 60 Hz as the
// program sets NR 0x05. The sound: TurboSound and the beeper, 48 kHz stereo. The keyboard: the Spectrum's
// matrix and the Next's extra keys (NR 0xB0, 0xB1) from the PC's keys by position; the pads: Mega Drive pads on
// the Next's two joystick connectors (the platform's six-button layout), in the modes the program sets (NR 0x05:
// Kempston, Mega Drive, Sinclair, cursor, user-defined keys); a mouse: the Kempston mouse.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>

#include "emu_platform.h"
#include "../version.h"
#include "nx.h"
#include "rmimage.h"
#include "rmprotect.h"

// RaspMetal: the frame is the Next's whole picture, 360 x 288: its 320 x 256 window (the core's
// rows, WINDOW_W half pixels wide) with 20 pixels of border on each side and 16 rows above and below, each in its raster
// line's border colour. The paper centred, 52 | 52: a real Next's HDMI shows 16 left of the
// window and 24 right (zxula_timing.vhd's c_hdmi_xmin/xmax, `hc` 88 to 447: the paper 48 | 56), its VGA 8 and 32 (`hc` 96
// to 455, 40 | 64: 0.5.6's)
#define WIDTH		720			// 360 in half pixels: the 640-wide modes whole
#define PITCH		(WIDTH * 4)
#define ROWS		288			// the platform shows the middle rows that fit, or VIDEO CROP's
#define WINDOW_W	640			// the core's rows: the Next's 320 x 256 window
#define WINDOW_X	40			// its left edge in the frame (20 pixels; 8 before)
#define WINDOW_Y	16			// its top row in the frame

int mkdir (const char *path, mode_t mode);		// <sys/stat.h>'s, without its stat (the machine has one)

static const char *const EXTS[] = {".nex", ".nxs", ".img", NULL};

#define BASE_STATE	"METALNEXT/system/base.nxs"	// NextZXOS resident, made by our own boot; never in git
#define BASE_IMAGE	"METALNEXT/nextzxos.img"		// what it is made from
#define FILES		"METALNEXT"			// MetalNext's own folder (the base, the boot ROM)
#define CARD		"SD:"				// the esxDOS stand-in serves the whole card
#define BOOT_ROM	"METALNEXT/system/nextboot.rom"	// the card's boot ROM, in place of the built-in one

static const uint8_t *s_Image;			// the loaded program or state, kept for RESET (the platform keeps it)
static uint8_t *s_Own;				// a NEX's part read by load_path (ours to free)
static size_t s_ImageSize;
static bool s_Nex;				// a NEX (else a state)
static uint8_t *s_Base;				// BASE_STATE, read once
static size_t s_BaseSize;
static uint8_t s_MouseX, s_MouseY, s_Wheel;
static bool s_Full;				// full mode: an SD image, the machine powered on
static const uint8_t *s_BootRom;		// the card's boot ROM or the built-in one
static char s_Name[64];				// the game being loaded (the base's notice names it)
static char s_Path[256], s_Dir[256];		// its card path ("METALNEXT/celeste.nex") and folder

// ---- the keyboard

#define K(row, bit)	(uint8_t) (0x80 | ((row) << 3) | (bit))		// a matrix key: row 0-7, bit 0-4
#define CS		K(0, 0)
#define SS		K(7, 1)

typedef struct { uint8_t usage, k1, k2, b0, b1; } nx_key_t;	// a PC key: up to two matrix keys, NR 0xB0/0xB1 bits

static const nx_key_t Keys[] = {
	{0x1D, K(0, 1)}, {0x1B, K(0, 2)}, {0x06, K(0, 3)}, {0x19, K(0, 4)},			// Z X C V
	{0x04, K(1, 0)}, {0x16, K(1, 1)}, {0x07, K(1, 2)}, {0x09, K(1, 3)}, {0x0A, K(1, 4)},	// A S D F G
	{0x14, K(2, 0)}, {0x1A, K(2, 1)}, {0x08, K(2, 2)}, {0x15, K(2, 3)}, {0x17, K(2, 4)},	// Q W E R T
	{0x1E, K(3, 0)}, {0x1F, K(3, 1)}, {0x20, K(3, 2)}, {0x21, K(3, 3)}, {0x22, K(3, 4)},	// 1 2 3 4 5
	{0x27, K(4, 0)}, {0x26, K(4, 1)}, {0x25, K(4, 2)}, {0x24, K(4, 3)}, {0x23, K(4, 4)},	// 0 9 8 7 6
	{0x13, K(5, 0)}, {0x12, K(5, 1)}, {0x0C, K(5, 2)}, {0x18, K(5, 3)}, {0x1C, K(5, 4)},	// P O I U Y
	{0x28, K(6, 0)}, {0x0F, K(6, 1)}, {0x0E, K(6, 2)}, {0x0D, K(6, 3)}, {0x0B, K(6, 4)},	// Enter L K J H
	{0x2C, K(7, 0)}, {0x10, K(7, 2)}, {0x11, K(7, 3)}, {0x05, K(7, 4)},			// Space M N B
	{0xE1, CS}, {0xE5, CS},								// Shifts: CAPS SHIFT
	{0xE0, SS}, {0xE4, SS}, {0xE2, SS}, {0xE6, SS},					// Ctrl, Alt: SYMBOL SHIFT
	{0x2A, CS, K(4, 0), 0, 0x80},							// Backspace: DELETE
	{0x50, CS, K(3, 4), 0x02}, {0x51, CS, K(4, 4), 0x04},				// Left, Down
	{0x52, CS, K(4, 3), 0x08}, {0x4F, CS, K(4, 2), 0x01},				// Up, Right
	{0x39, CS, K(3, 1), 0, 0x02},							// Caps Lock
	// the Next's own keys (NR 0xB1 as nextreg.txt): Esc and Pause BREAK, Tab TRUE
	// VIDEO, the key above Tab (` or º) EDIT, the two right of P ([ ], or ` + on a Spanish keyboard) INV VIDEO and
	// GRAPH, the key left of Enter (ISO's # or ç, US \) EXTEND
	{0x29, CS, K(7, 0), 0, 0x20}, {0x48, CS, K(7, 0), 0, 0x20},			// Esc, Pause: BREAK
	{0x2B, CS, K(3, 2), 0, 0x08},							// Tab: TRUE VIDEO
	{0x35, CS, K(3, 0), 0, 0x40},							// ` º: EDIT
	{0x2F, CS, K(3, 3), 0, 0x10}, {0x30, CS, K(4, 1), 0, 0x04},			// [ ]: INV VIDEO, GRAPH
	{0x32, CS, SS, 0, 0x01}, {0x31, CS, SS, 0, 0x01},				// ISO #, US \: EXTEND
	// the keypad's digits and Enter
	{0x59, K(3, 0)}, {0x5A, K(3, 1)}, {0x5B, K(3, 2)}, {0x5C, K(3, 3)}, {0x5D, K(3, 4)},	// 1-5
	{0x5E, K(4, 4)}, {0x5F, K(4, 3)}, {0x60, K(4, 2)}, {0x61, K(4, 1)}, {0x62, K(4, 0)},	// 6-9, 0
	{0x58, K(6, 0)},								// Enter
	{0x36, SS, K(7, 3), 0x20}, {0x37, SS, K(7, 2), 0x10},				// , .
	{0x33, SS, K(5, 1), 0x80}, {0x34, SS, K(5, 0), 0x40},				// ; "
	{0x2D, SS, K(6, 3)}, {0x2E, SS, K(6, 1)}, {0x38, SS, K(0, 4)},			// - = /
};

static void reset (void);

static void Keyboard (void)
{
	uint8_t held[32], pressed[32];
	emu_key_usages (held, pressed);
	uint8_t rows[8] = {0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F};	// active low
	uint8_t b0 = 0, b1 = 0;
	for (unsigned i = 0; i < sizeof Keys / sizeof Keys[0]; i++)
	{
		const nx_key_t *k = &Keys[i];
		if (!((held[k->usage >> 3] | pressed[k->usage >> 3]) & (1 << (k->usage & 7))))
		{
			continue;
		}
		if (k->k1) rows[(k->k1 >> 3) & 7] &= (uint8_t) ~(1 << (k->k1 & 7));
		if (k->k2) rows[(k->k2 >> 3) & 7] &= (uint8_t) ~(1 << (k->k2 & 7));
		b0 |= k->b0;
		b1 |= k->b1;
	}
	memcpy (nx.keys, rows, sizeof rows);
	nx.ext_keys[0] = b0;
	nx.ext_keys[1] = b1;
	// the Next's function keys, each when it goes down (on a Next: the NMI button with a digit, or the reset button).
	// F9 the Multiface's NMI, F10 DivMMC's DRIVE; F1 a hard reset, F4 a soft reset, F3 50/60 Hz, F8 the
	// CPU speed (the core's nx_hotkey). Quick mode has no card for NextZXOS to start from: there
	// F1 and F4 start the program again, as the menu's RESET
	static bool s_Fn[11];
	for (int f = 1; f <= 10; f++)
	{
		const unsigned u = 0x3A + (unsigned) f - 1;			// F1's usage 0x3A
		const bool down = ((held[u >> 3] | pressed[u >> 3]) >> (u & 7)) & 1;
		if (down && !s_Fn[f])
		{
			if (f == 9) nx_nmi_button (NX_NMI_MF);
			else if (f == 10) nx_nmi_button (NX_NMI_DRIVE);
			else if ((f == 1 || f == 4) && !s_Full) reset ();
			else nx_hotkey (f);
		}
		s_Fn[f] = down;
	}
}

static uint16_t Joystick (uint16_t p)			// a six-button pad as the Next's joystick connector (zxnext.vhd:3441:
{							// right, left, down, up, B, C, A, Start, Y, Z, X, Mode; nx.joy)
	return (uint16_t) (((p & EMU_PAD6_RIGHT) ? 0x001 : 0) | ((p & EMU_PAD6_LEFT) ? 0x002 : 0)
			   | ((p & EMU_PAD6_DOWN) ? 0x004 : 0) | ((p & EMU_PAD6_UP) ? 0x008 : 0)
			   | (p & (EMU_PAD6_B | EMU_PAD6_C | EMU_PAD6_A | EMU_PAD6_START))	// the same bits 4-7
			   | ((p & EMU_PAD6_Y) ? 0x100 : 0) | ((p & EMU_PAD6_Z) ? 0x200 : 0)
			   | ((p & EMU_PAD6_X) ? 0x400 : 0) | ((p & EMU_PAD6_MODE) ? 0x800 : 0));
}

static void NcPad (void)				// player 1's pad as the NCJOY adapter's (nx_ncjoy.c); no pad: neutral,
{							// as the adapter with none. Home stays the menu's, no pad's Share is known
	static const struct { uint32_t from; uint16_t to; } Map[] =
	{
		{EMU_ANALOG_A, NX_NC_A}, {EMU_ANALOG_B, NX_NC_B}, {EMU_ANALOG_X, NX_NC_X}, {EMU_ANALOG_Y, NX_NC_Y},
		{EMU_ANALOG_SELECT, NX_NC_BACK}, {EMU_ANALOG_START, NX_NC_START}, {EMU_ANALOG_L3, NX_NC_L3},
		{EMU_ANALOG_R3, NX_NC_R3}, {EMU_ANALOG_LB, NX_NC_LB}, {EMU_ANALOG_RB, NX_NC_RB}, {EMU_ANALOG_UP, NX_NC_UP},
		{EMU_ANALOG_DOWN, NX_NC_DOWN}, {EMU_ANALOG_LEFT, NX_NC_LEFT}, {EMU_ANALOG_RIGHT, NX_NC_RIGHT},
	};
	emu_analog_t p;
	if (!emu_pad_analog (0, &p)) memset (&p, 0, sizeof p);
	uint16_t b = 0;
	for (unsigned i = 0; i < sizeof Map / sizeof Map[0]; i++) if (p.buttons & Map[i].from) b |= Map[i].to;
	nx.nc_pad[0] = (uint8_t) (p.lx + 128);
	nx.nc_pad[1] = (uint8_t) (p.ly + 128);
	nx.nc_pad[2] = (uint8_t) (p.rx + 128);
	nx.nc_pad[3] = (uint8_t) (p.ry + 128);
	nx.nc_pad[4] = p.lt;
	nx.nc_pad[5] = p.rt;
	nx.nc_pad[6] = (uint8_t) b;
	nx.nc_pad[7] = (uint8_t) (b >> 8);
}

static void Mouse (void)
{
	int dx, dy, wheel;
	unsigned buttons;
	if (!emu_mouse (&dx, &dy, &wheel, &buttons))
	{
		return;
	}
	s_MouseX = (uint8_t) (s_MouseX + dx);
	s_MouseY = (uint8_t) (s_MouseY - dy);			// the Kempston mouse's Y grows upwards
	s_Wheel = (uint8_t) (s_Wheel + wheel);
	nx.mouse_x = s_MouseX;
	nx.mouse_y = s_MouseY;
	nx.mouse_wheel = s_Wheel & 15;
	nx.mouse_buttons = (uint8_t) (((buttons & 1) ? 2 : 0) | ((buttons & 2) ? 1 : 0) | (buttons & 4));	// R, L, M
}

// ---- the machine

static const char *palette_label (int palette)		{ (void) palette; return "RGB"; }

static uint32_t color_rgb (uint8_t v, int palette)	{ (void) v; (void) palette; return 0; }
static cvbsfb_yuv_t color (uint8_t v, int palette)	{ (void) v; (void) palette; return (cvbsfb_yuv_t) {0, 0, 0}; }

static int OpenCard (const char *path, bool writable);
static const uint8_t *BootRom (void);

static bool ReadBase (void)
{
	FILE *f = fopen (BASE_STATE, "rb");
	if (f == NULL)
	{
		return false;
	}
	fseek (f, 0, SEEK_END);
	const long n = ftell (f);
	fseek (f, 0, SEEK_SET);
	s_Base = n > 0 ? (uint8_t *) malloc ((size_t) n) : NULL;
	s_BaseSize = s_Base != NULL ? fread (s_Base, 1, (size_t) n, f) : 0;
	fclose (f);
	if (s_Base != NULL && s_BaseSize != (size_t) n)
	{
		free (s_Base);
		s_Base = NULL;
	}
	return s_Base != NULL;
}

// What the base is made from: the image's path, size and FatFs date and time, and the core's base version (a base
// made from anything else, from an older copy or by an older core, is made again)
static bool BaseKey (char *key, size_t n)
{
	uint64_t size;
	uint32_t stamp;
	if (!rm_file_stamp ("SD:/" BASE_IMAGE, &size, &stamp))
	{
		return false;
	}
	snprintf (key, n, "%s %llu %08lx base %d", BASE_IMAGE, (unsigned long long) size, (unsigned long) stamp, NX_BASE_VERSION);
	return true;
}

static void Notice (int step, int percent)
{
	static const char *const steps[] = {"THE FIRMWARE", "THE WELCOME PAGE", "THE MENU", "THE COMMAND LINE", "SAVING"};
	char line[128], detail[80];
	snprintf (line, sizeof line, "for %s and every NEX program: once, about 4 seconds", s_Name);
	snprintf (detail, sizeof detail, "step %d of 5: boot, welcome, menu, command line, save", step + 1);
	const emu_progress_t p = {"PREPARING NEXTZXOS", line, steps[step], detail, BASE_IMAGE "  to  " BASE_STATE,
				  percent};
	emu_progress (&p);
}

// NextZXOS brought to its Command Line from BASE_IMAGE by our own boot (read only),
// as jnext makes its warm start, the machine written as BASE_STATE with the key it was made from; the notice shown
// meanwhile. 0 on success
static int MakeBase (const char *key)
{
	if (nx.ram == NULL && (nx.ram = (uint8_t *) calloc (1, NX_RAM_BYTES)) == NULL)
	{
		return -1;
	}
	Notice (NX_WARM_BOOT, 0);
	if (OpenCard (BASE_IMAGE, false) != 0)
	{
		printf ("metalnext: cannot open %s\n", BASE_IMAGE);
		return -1;
	}
	nx_rtc_now = emu_local_time;
	nx_esxdos_root (NULL, false);
	nx_power_on (BootRom ());
	nx_warm_begin ();
	int s;
	do
	{
		s = nx_warm_step ();
		const unsigned f = nx_warm_frames ();
		if (f % 12 == 0 && s < NX_WARM_DONE)
		{
			Notice (s, (int) (f < 700 ? f * 95 / 700 : 95));
		}
	}
	while (s != NX_WARM_DONE && s != NX_WARM_FAILED);
	nx_sd_close ();
	if (s == NX_WARM_FAILED)
	{
		printf ("metalnext: NextZXOS not brought to its Command Line: %s\n", nx_warm_why ());
		return -1;
	}
	Notice (4, 97);
	mkdir (FILES "/system", 0777);			// a card that has never had a base (an error if it exists)
	const int r = nx_save_nxs (BASE_STATE, key);
	printf ("metalnext: %s made from %s after %u frames%s\n", BASE_STATE, BASE_IMAGE, nx_warm_frames (),
		r == 0 ? "" : ", NOT written");
	return r;
}

// The base read, made first if it is missing or was made from something else than BASE_IMAGE as it is now (without
// the image, whatever base there is)
static bool Base (void)
{
	char key[160], made[160];
	const bool image = BaseKey (key, sizeof key);
	if (s_Base == NULL)
	{
		ReadBase ();
	}
	if (s_Base != NULL && (!image || (nx_nxs_made (s_Base, s_BaseSize, made, sizeof made) && strcmp (made, key) == 0)))
	{
		return true;
	}
	if (!image)
	{
		printf ("metalnext: no %s and no %s to make it from\n", BASE_STATE, BASE_IMAGE);
		return false;
	}
	if (MakeBase (key) == 0)
	{
		free (s_Base);
		s_Base = NULL;
		ReadBase ();
	}
	return s_Base != NULL;				// a new one, or else the old one
}

// a program's esxDOS calls served from the whole card, its own folder the current one; the card's
// boot files never written or removed
static bool Writable (const char *path)
{
	const char *rel = strncmp (path, CARD "/", sizeof CARD) == 0 ? path + sizeof CARD : path;
	while (*rel == '/') rel++;
	return RMProtection (rel) == 0;
}

// the streamed files mapped as full mode's image is (rmimage: their clusters once, no FatFs seeks; through stdio
// Atic Atac's three streams in its 111 MB file came late)
static bool CardRead (void *ctx, uint64_t sector, uint8_t *buf);
static bool CardReadN (void *ctx, uint64_t sector, uint8_t *buf, unsigned count);
static void CardClose (void *ctx);

static bool RegionOpen (const char *path, nx_sd_disk_t *disk)
{
	char why[80];
	rm_image_t *img = rm_image_open (path, why, sizeof why);
	if (img == NULL)
	{
		printf ("metalnext: %s not mapped (%s): its stream through stdio\n", path, why);
		return false;
	}
	*disk = (nx_sd_disk_t) {rm_image_sectors (img), CardRead, NULL, CardClose, img, CardReadN};
	return true;
}

static void Serve (void)
{
	nx_esxdos_region_opener (RegionOpen);
	nx_esxdos_root (CARD, true);
	nx_esxdos_cwd (s_Dir);
	nx_esxdos_guard (Writable);
}

// A NEX onto NextZXOS's state, or a state; 0 on success
static int Start (const uint8_t *image, size_t size, bool nex)
{
	nx_rtc_now = emu_local_time;				// the RTC: the Pi's time, once known
	if (!nex)
	{
		const int r = nx_load_nxs (image, size);
		Serve ();
		return r;
	}
	if (!Base () || nx_load_nxs (s_Base, s_BaseSize) != 0)
	{
		return -1;
	}
	char why[96];
	if (nx_nex_load (image, size, false, why, sizeof why) != 0)
	{
		printf ("metalnext: the NEX not loaded (%s)\n", why);
		return -1;
	}
	Serve ();
	uint32_t payload;
	if (nx_nex_handle (&payload))				// its file kept open: the stand-in's handle 2
	{
		nx_esxdos_nex (s_Path, payload);
	}
	return 0;
}

static esp_err_t load (const char *name, uint8_t *rom, size_t size);

// a NEX taken by its path, only the part its loader needs read
// (its header, the blocks before the banks, the banks it declares: nx_nex_need), the rest (a program's own data, Atic Atac's
// 109 MB) left on the card for the program to stream: Atic Atac read whole took 35 s on the 3B+. A header
// nx_nex_need doesn't take: ESP_ERR_NOT_SUPPORTED, the platform reads the file and load says why
static esp_err_t LoadNexPart (const char *name, const char *path)
{
	FILE *f = fopen (path, "rb");
	if (f == NULL) return ESP_ERR_NOT_SUPPORTED;
	uint8_t head[512];
	const size_t need = fread (head, 1, sizeof head, f) == sizeof head ? nx_nex_need (head, false) : 0;
	uint8_t *buf = need >= sizeof head ? (uint8_t *) malloc (need) : NULL;
	bool ok = buf != NULL;
	if (ok)
	{
		memcpy (buf, head, sizeof head);
		ok = fread (buf + sizeof head, 1, need - sizeof head, f) == need - sizeof head;
	}
	fclose (f);
	if (!ok)
	{
		free (buf);
		return ESP_ERR_NOT_SUPPORTED;
	}
	free (s_Own);
	s_Own = NULL;
	const esp_err_t r = load (name, buf, need);
	if (r != ESP_OK)
	{
		free (buf);
		return r;
	}
	s_Own = buf;
	return ESP_OK;
}

static esp_err_t load (const char *name, uint8_t *rom, size_t size)
{
	snprintf (s_Name, sizeof s_Name, "%s", name);	// the platform gives it without its extension
	if (s_Full)
	{
		nx_sd_close ();
		s_Full = false;
	}
	const bool nex = !(size >= 4 && memcmp (rom, "NXS1", 4) == 0);	// a state begins NXS1; NEX files "Next"
	
	if (Start (rom, size, nex) != 0)
	{
		return ESP_FAIL;
	}
	s_Nex = nex;
	s_Image = rom;
	s_ImageSize = size;
	s_MouseX = nx.mouse_x;
	s_MouseY = nx.mouse_y;
	s_Wheel = nx.mouse_wheel;
	return ESP_OK;
}

// Full mode: the machine powered on with the SD image at path; else ESP_ERR_NOT_SUPPORTED (the platform reads the
// file and calls load)
static bool CardRead (void *ctx, uint64_t sector, uint8_t *buf)
{
	return rm_image_read ((rm_image_t *) ctx, sector, buf, 1);
}

static bool CardReadN (void *ctx, uint64_t sector, uint8_t *buf, unsigned count)	// CMD18's read-ahead
{
	return rm_image_read ((rm_image_t *) ctx, sector, buf, count);
}

static bool CardWrite (void *ctx, uint64_t sector, const uint8_t *buf)
{
	return rm_image_write ((rm_image_t *) ctx, sector, buf, 1);
}

static void CardClose (void *ctx)
{
	rm_image_close ((rm_image_t *) ctx);
}

// The image as the Next's card: its clusters mapped onto our card's sectors once (rmimage), so NextZXOS's jumps
// between the image's FAT and its data cost no FatFs seeks (a 1 GB image: 51 late frames through stdio);
// stdio if it can't be mapped. While it is open the file must not be deleted or rewritten (the link's rm, put)
static int OpenCard (const char *path, bool writable)
{
	char fp[300], why[80];
	snprintf (fp, sizeof fp, "SD:/%s", path);
	rm_image_t *img = rm_image_open (fp, why, sizeof why);
	if (img == NULL)
	{
		printf ("metalnext: %s not mapped (%s): through stdio\n", path, why);
		return nx_sd_open (path, writable);
	}
	printf ("metalnext: %s mapped, %llu sectors in %u runs\n", path, (unsigned long long) rm_image_sectors (img),
		rm_image_runs (img));
	const nx_sd_disk_t disk = {rm_image_sectors (img), CardRead, CardWrite, CardClose, img, CardReadN};
	return nx_sd_open_disk (&disk, writable);
}

static const uint8_t *BootRom (void)		// the card's, read once, or the one built in
{
	if (s_BootRom == NULL)
	{
		static uint8_t rom[8192];
		FILE *f = fopen (BOOT_ROM, "rb");
		const size_t n = f != NULL ? fread (rom, 1, sizeof rom, f) : 0;
		if (f != NULL) fclose (f);
		s_BootRom = n == sizeof rom ? rom : nx_bootrom;
		printf ("metalnext: the boot ROM %s\n", s_BootRom == rom ? BOOT_ROM : "built in");
	}
	return s_BootRom;
}

static esp_err_t load_path (const char *name, const char *path, const char *ext)
{
	(void) name;
	snprintf (s_Path, sizeof s_Path, "%s", path);		// every game's path, the platform's first call
	snprintf (s_Dir, sizeof s_Dir, "%s", path);
	char *slash = strrchr (s_Dir, '/');
	if (slash != NULL) *slash = '\0'; else s_Dir[0] = '\0';
	if (strcasecmp (ext, ".nex") == 0)
	{
		return LoadNexPart (name, path);
	}
	if (strcasecmp (ext, ".img") != 0)
	{
		return ESP_ERR_NOT_SUPPORTED;
	}
	nx_rtc_now = emu_local_time;				// the RTC: the Pi's time, once known
	BootRom ();
	if (nx.ram == NULL && (nx.ram = (uint8_t *) calloc (1, NX_RAM_BYTES)) == NULL)
	{
		return ESP_FAIL;
	}
	if (OpenCard (path, true) != 0)
	{
		printf ("metalnext: cannot open %s\n", path);
		return ESP_FAIL;
	}
	nx_esxdos_root (NULL, false);				// NextZXOS's own esxDOS reads the image
	nx_power_on (s_BootRom);
	s_Full = true;
	s_Image = NULL;
	s_MouseX = nx.mouse_x;
	s_MouseY = nx.mouse_y;
	s_Wheel = nx.mouse_wheel;
	return ESP_OK;
}

static void unload (void)
{
	s_Image = NULL;
	free (s_Own);
	s_Own = NULL;
	if (s_Full)
	{
		nx_sd_close ();
		s_Full = false;
	}
}
static bool pal (void)			{ return !nx.hz60; }
static int mapper (void)		{ return -1; }
static int screen_width (void)		{ return WIDTH; }

// the border beyond the window, each row in its raster line's colour (the core's, recorded as it drew the frame)
static void Border (uint32_t *fb)
{
	for (int y = 0; y < ROWS; y++)
	{
		const int row = y - WINDOW_Y;
		const uint32_t c = nx_row_border (row);
		uint32_t *p = fb + y * WIDTH;
		if (row < 0 || row >= 256)
		{
			for (int x = 0; x < WIDTH; x++) p[x] = c;
			continue;
		}
		for (int x = 0; x < WINDOW_X; x++) p[x] = c;
		for (int x = WINDOW_X + WINDOW_W; x < WIDTH; x++) p[x] = c;
	}
}

static void frame6 (const uint16_t pads[EMU_PADS])	// the pads as Mega Drive pads, the Next's own: the program's
{							// joystick modes (NR 0x05) decide what it sees
	Keyboard ();
	Mouse ();
	NcPad ();
	const bool nc = nx_ncjoy_active ();		// player 1's pad is the adapter alone, on the right
	nx.joy[0] = Joystick (pads[nc ? 1 : 0]);	// socket (its joystick lines released); player 2's goes to the left one
	nx.joy[1] = nc ? 0 : Joystick (pads[1]);
	// a frame the platform won't show (the first of two in a refresh: a 60 Hz program on a 50 Hz display) runs without
	// its rows drawn (Pogie's 3.3 ms); the framebuffer keeps the last frame drawn. 640 wide: the core doubles
	// a 320-wide row's pixels as it stores them
	uint32_t *fb = emu_frame_shown () ? (uint32_t *) emu_framebuffer () : NULL;
	nx_run_frame_to (fb != NULL ? fb + WINDOW_Y * WIDTH + WINDOW_X : NULL, WIDTH, WINDOW_W, 0, 256);
	if (fb != NULL)
	{
		Border (fb);
	}
	if (nx_ncjoy_rumble ()) emu_pad_rumble (0, 70);		// the adapter's pulse, about 70 ms (its guide)
}

static const int16_t *samples (int *n)		{ *n = 0; return NULL; }
static const int16_t *samples_stereo (int *n)	{ return nx_sound_take (n); }

static void reset (void)			// the program or the state again, from the start; full mode: power on again
{
	if (s_Full)
	{
		nx_power_on (s_BootRom);
	}
	else if (s_Image != NULL)
	{
		Start (s_Image, s_ImageSize, s_Nex);
	}
}

static uint8_t *battery (size_t *len)		{ *len = 0; return NULL; }
// Saved states (the menu's, the link's): the running machine as an .nxs, the same file as a program's state picked
// from METALNEXT/ (the writer). Not in full mode: a state would go back to a NextZXOS whose memory no longer
// matches the image it has written since (its FAT, its files). A program's open files (the esxDOS stand-in's) are
// closed on loading
static int state_save (const char *path)
{
	if (s_Full)
	{
		return ESP_ERR_NOT_SUPPORTED;
	}
	return nx_save_nxs (path, NULL) == 0 ? 0 : -1;
}

static int state_load (const char *path)
{
	if (s_Full)
	{
		return ESP_ERR_NOT_SUPPORTED;
	}
	FILE *f = fopen (path, "rb");
	if (f == NULL)
	{
		return -1;
	}
	fseek (f, 0, SEEK_END);
	const long n = ftell (f);
	fseek (f, 0, SEEK_SET);
	uint8_t *data = n > 0 ? (uint8_t *) malloc ((size_t) n) : NULL;
	const size_t got = data != NULL ? fread (data, 1, (size_t) n, f) : 0;
	fclose (f);
	const int r = got == (size_t) n && got != 0 ? nx_load_nxs (data, got) : -1;
	free (data);
	if (r != 0)
	{
		return -1;
	}
	Serve ();
	s_MouseX = nx.mouse_x;
	s_MouseY = nx.mouse_y;
	s_Wheel = nx.mouse_wheel;
	return 0;
}

static void stat (char *out, size_t n)
{
	snprintf (out, n, "frame=%u hz=%u z80n_unknown=%u", (unsigned) nx.frame, nx.hz60 ? 60u : 50u, nx_z80n_unknown);
}

// The OSD's line: the Next's CPU speed as it runs (nx.div: 8 at 3.5 MHz ... 1 at 28)
static bool osd_line (char *label, size_t label_n, char *value, size_t value_n)
{
	snprintf (label, label_n, "NEXT");
	snprintf (value, value_n, "%s", nx.div == 8 ? "3.5MHz" : nx.div == 4 ? "7MHz" : nx.div == 2 ? "14MHz" : "28MHz");
	return true;
}

// the inner menu's rows: NMI and DRIVE always; a program's states, or NextZXOS's two resets
static int menu_caps (void)
{
	return EMU_CAP_NMI | EMU_CAP_DRIVE | (s_Full ? EMU_CAP_RESET_KINDS : EMU_CAP_STATES);
}

// a program from GAMES gone back to NextZXOS (a jump to 0, its NR 0x02 reset): on a Next
// NextZXOS starts again from its card and shows the Browser; here (no card in quick mode) the platform stops the game and
// goes back to GAMES. Not in full mode, where NextZXOS has its image
static bool ended (char *why, size_t n)
{
	if (s_Full || !nx_esxdos_left ())
	{
		return false;
	}
	snprintf (why, n, "went back to NextZXOS");
	return true;
}

static void button (int which)
{
	switch (which)
	{
	case EMU_BUTTON_NMI:		nx_nmi_button (NX_NMI_MF);	break;
	case EMU_BUTTON_DRIVE:		nx_nmi_button (NX_NMI_DRIVE);	break;
	case EMU_BUTTON_SOFT_RESET:	if (s_Full) nx_hotkey (4); else reset ();	break;
	case EMU_BUTTON_HARD_RESET:	if (s_Full) nx_hotkey (1); else reset ();	break;
	}
}

extern const struct emu_ui metalnext_ui;		// nxui.cpp: MetalNext's own screens

const emu_machine_t METALNEXT_MACHINE = {
	.id = "metalnext",
	.title = "METALNEXT",
	.dir = "METALNEXT",
	.exts = EXTS,
	.pitch = PITCH,				// 720 half pixels of 32 bits (rgb32, half_pixels)
	.overdraw = 0,
	.guard = 0,
	.palettes = 1,
	.default_palette = 0,
	.palette_label = palette_label,
	.color = color,
	.color_rgb = color_rgb,
	.load = load,
	.unload = unload,
	.pal = pal,
	.mapper = mapper,
	.frame6 = frame6,			// the pads as six-button Mega Drive pads (the layout)
	.screen_width = screen_width,
	.samples = samples,
	.samples_stereo = samples_stereo,
	.reset = reset,
	.battery = battery,
	.state_save = state_save,
	.state_load = state_load,
	.stat = stat,
	.rgb32 = true,
	.keyboard_own = true,			// the Spectrum's keyboard; pads only for the joysticks
	.load_path = load_path,			// full mode's SD images, not read into memory
	.screen_height = ROWS,			// all 288 on PAL and HDMI 576p, the middle 240 on 480 lines; VIDEO CROP's
	.standalone = true,			// launched (APPS/metalnext/) or in a card's root, no launcher
	.esc_own = true,			// Esc is BREAK; F12 the menu, F12 held 1 s back to the launcher
	.ui = &metalnext_ui,			// the outer screen, the inner menu's look
	.net_full = 1,				// NETWORK, the launcher's page whole
	.menu_caps = menu_caps,
	.button = button,
	.half_pixels = true,			// the frame is 720 wide, drawn at the size of 360
	.sound_gain_hdmi = 2,			// Celeste peaked near 3,500, Pogie's start
	.sound_gain_tv = 4,			// 10,408: 2x leaves it under the limiter's knee, 4x rounds it off
	.osd_line = osd_line,			// the OSD's NEXT line
	.version = METALNEXT_VERSION,		// ABOUT's technical page
	.crop_rows = 256,			// VIDEO CROP 256P at 720p and 1080p
	.ended = ended,				// a program from GAMES gone back to NextZXOS
};
