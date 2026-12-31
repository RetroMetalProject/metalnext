// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// emu_platform for the Pi: what the emulator apps share, behind the same machine
// description as the ESP32 version's components/emu_platform (its include/emu_platform.h at 018e441, by the
// same author). A machine (a core and its glue) fills in an emu_machine_t; the platform gives it the
// picture (HDMI, 32-bit), the sound (HDMI), the keyboard and pads (rminput), the card's games in a
// picker, the menu, battery saves, save states and link commands.
//
// The machine part below is the ESP32 version's, field for field; RaspMetal's changes are marked. The
// platform part declares only what the machines' glue calls, and the Pi's own entry point.
#ifndef RM_EMU_PLATFORM_H
#define RM_EMU_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"		// compat/: stand-ins for the ESP32's types
#include "cvbs_fb.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- the machine (the ESP32 version's) */

// A pad's buttons, as the NES's (the machine maps them to its own): A is the right action button
// (the NES's A, the Master System's 2), B the left one
#define EMU_PAD_A      0x01
#define EMU_PAD_B      0x02
#define EMU_PAD_SELECT 0x04
#define EMU_PAD_START  0x08
#define EMU_PAD_UP     0x10
#define EMU_PAD_DOWN   0x20
#define EMU_PAD_LEFT   0x40
#define EMU_PAD_RIGHT  0x80

// RaspMetal: a six-button pad (frame6), 16 bits in the Mega Drive's own order (Genesis Plus
// GX's INPUT_*). The keyboard: the arrows, Z X C = A B C, A S D = X Y Z, Enter Start, Tab Mode; a pad:
// the d-pad or stick, west A, south B, east C, LB X, north Y, RB Z, Select Mode, Start
#define EMU_PAD6_UP    0x0001
#define EMU_PAD6_DOWN  0x0002
#define EMU_PAD6_LEFT  0x0004
#define EMU_PAD6_RIGHT 0x0008
#define EMU_PAD6_B     0x0010
#define EMU_PAD6_C     0x0020
#define EMU_PAD6_A     0x0040
#define EMU_PAD6_START 0x0080
#define EMU_PAD6_Z     0x0100
#define EMU_PAD6_Y     0x0200
#define EMU_PAD6_X     0x0400
#define EMU_PAD6_MODE  0x0800

#define EMU_SCREEN_W   256              // pixels shown a row (a machine's game may ask for up to 352: screen_width)
#define EMU_PADS       5                // joypads
#define EMU_SCREEN_H   240              // rows: a machine with fewer draws them centred
#define EMU_SCREEN_H_MAX 288            // RaspMetal (0065: the Next's 288): a machine's screen_height, at most
#define SOUND_HZ       22050            // the samples a machine makes, a second
#define EMU_MACHINE_ROWS 4              // RaspMetal: a machine's own rows, `setting` and more_settings

// RaspMetal: a row of the machine's own in the in-game menu and SETTINGS, as `setting`'s fields
typedef struct {
    const char *label;                  // "JOYSTICK SWAP"
    int values;                         // its values, 0 to values - 1, round
    int default_value;
    const char *(*value_label)(int value);  // "NO", "1" RMUI_SWAP "2"
    const char *(*set)(int value);      // applied at boot, before each game and when changed; a note for the menu, or NULL
    unsigned flags;                     // EMU_ROW_*
} emu_setting_t;
// RaspMetal: a row in INPUT (under the machine's name, as BUTTONS) instead of SETTINGS; a row
// each game remembers (in <dir>/games.txt, the values other than the default; a game not there starts at the default; the
// outer screen's row is the last game's)
enum { EMU_ROW_INPUT = 1, EMU_ROW_PER_GAME = 2 };

typedef struct {
    const char *id;                     // "sms": the tools' name
    const char *title;                  // "MASTER SYSTEM": the picker's and the menu's title
    const char *dir;                    // "SMS": the card's folder of games, saves and states
    const char *const *exts;            // the games' extensions, NULL-terminated: ".sms"
    int pitch;                          // framebuffer bytes a row (>= EMU_SCREEN_W + overdraw)
    int overdraw;                       // where pixel 0 is in a row; 4-byte aligned
    int guard;                          // bytes allocated past the framebuffer, for a core that may draw
                                        // below its 240 rows
    int lead_lines;                     // (composite only)
    int ring_lines;                     // (composite only)
    int video_heap_max;                 // (composite only)
    int sample_phase;                   // (composite only)
    // Colours: a framebuffer byte is a colour of its own. 192-199 are the platform's on the ESP32;
    // on the Pi the platform's screens are drawn apart from the game, so the machine may use all 256.
    const uint8_t *gui;
    int palettes;                       // palettes to choose from (1: no PALETTE in the menu)
    int default_palette;
    const char *(*palette_label)(int palette);
    cvbsfb_yuv_t (*color)(uint8_t value, int palette);  // used when color_rgb is NULL
    // The game: its ROM stays in place while it runs
    esp_err_t (*load)(const char *name, uint8_t *rom, size_t size);
    void (*unload)(void);
    bool (*pal)(void);                  // a 50 Hz machine (PAL), else 60 Hz
    int (*mapper)(void);                // for `stat`; -1 if none
    void (*frame)(const uint8_t pads[EMU_PADS]);  // one frame into emu_framebuffer(), its samples ready
    int (*screen_width)(void);          // the game's width in pixels (up to 352), or NULL / 0: 256
                                        // (RaspMetal: also the Pi's, each frame, up to EMU_RGB_W for rgb32)
    bool keyboard_free;                 // the keyboard takes the first joypad without a pad (else joypad 1)
    int default_width;                  // (composite only)
    const int16_t *(*samples)(int *n);  // the last frame's sound, mono at SOUND_HZ
    void (*reset)(void);                // the console's reset button: battery RAM kept
    uint8_t *(*battery)(size_t *len);   // the battery RAM, or NULL
    int (*state_save)(const char *path);   // 0 on success; RaspMetal: ESP_ERR_NOT_SUPPORTED: no states
    int (*state_load)(const char *path);   //   for this game (the menu says so)
    void (*stat)(char *out, size_t n);  // its own figures for `stat`, or NULL
    const char *setting;                // a setting of the machine's own (the Master System's FM), or NULL
    int settings;
    int default_setting;
    const char *(*setting_label)(int value);
    const char *(*setting_set)(int value);
    // RaspMetal: the colour of a framebuffer byte as 0xRRGGBB, for HDMI (NULL: from `color`'s Y, U, V)
    uint32_t (*color_rgb)(uint8_t value, int palette);
    // RaspMetal: the framebuffer holds 32-bit pixels, 0xFFRRGGBB, `pitch` bytes a row, the game's
    // width each frame from screen_width (up to EMU_RGB_W); `color` and `color_rgb` are not used for the game
    bool rgb32;
    // RaspMetal: the game always at the TV's width on HDMI (960 across at 720p), no PICTURE row
    bool tv_width;
    // RaspMetal: the last frame's sound in stereo, left and right interleaved, *n frames at the
    // machine's own rate (any: they are stretched to the frame's time, as `samples`), in place of `samples`
    const int16_t *(*samples_stereo)(int *n);
    // RaspMetal: one frame with six-button pads (EMU_PAD6_*), in place of `frame`; no BUTTONS row
    void (*frame6)(const uint16_t pads[EMU_PADS]);
    // RaspMetal: a game's release for the picker, read from its file when the card is scanned:
    // a short tag ("USA", "JPN", "EUR"), marked when it runs at 50 Hz, and a line for the selected game
    // ("header J U E, runs as USA, 60 Hz"); false: none
    bool (*release)(const char *path, char tag[8], char info[64], bool *marked);
    // RaspMetal: a pixel's shape on a TV for the game's width (its dot clock's), *num / *den as
    // wide as tall (the PC Engine: 8 / 7 up to 288 pixels, 6 / 7 above), or NULL. ASPECT RATIO's
    // TV is that shape, and composite's NATIVE takes it (2.5 samples for an 8:7 pixel)
    void (*pixel_shape)(int width, int *num, int *den);
    // RaspMetal: BUTTONS starts NORMAL (south and west give EMU_PAD_B), not INVERT
    bool buttons_normal;
    // RaspMetal: the machine reads the whole keyboard itself (emu_key_usages): none of it is put on
    // the joypads (the pads still are). Esc and F12 still open the menu, Esc held 1 s still leaves (unless esc_own).
    // Keys held as the game resumes (from the picker or the menu) reach it only once let go, and none pressed in
    // the menu reach it
    bool keyboard_own;
    // RaspMetal: the rows the machine draws, up to EMU_SCREEN_H_MAX (0: EMU_SCREEN_H). The platform
    // shows as many as the output has room for at its scale, the middle ones: the ZX Spectrum Next's 256 all on
    // PAL composite and at 1080p, the middle 240 at 720p and on the 60 Hz standards (as the games)
    int screen_height;
    // RaspMetal: a game the machine takes by its path, not read into memory (the Next's SD images, up to
    // gigabytes): ESP_OK taken, ESP_ERR_NOT_SUPPORTED to have the platform read it and call load as usual, else
    // not a game. path is the card's ("METALNEXT/nextzxos.img"), ext its extension (".img")
    esp_err_t (*load_path)(const char *name, const char *path, const char *ext);
    // RaspMetal (zepto8): a small picture (PICO-8's 128 x 128). On HDMI the PICTURE row is INTEGER (the default:
    // whole pixels, every row) and FILTERED (every row filling the height); on composite two TV lines a row, the PICTURE
    // row 2X (the default: square pixels, the middle rows that fit, 120 at 60 Hz) and FIT (every row in the TV's lines,
    // area-weighted)
    bool small_picture;
    // RaspMetal (MetalNext): the machine may run standalone, its kernel in a card's root with no launcher.
    // Booted with no rmapp= (components/rmapps), it offers no EXIT TO LAUNCHER and ignores the exit gesture, keeps
    // its own video modes in the root's app.txt (components/rmvideo), and starts the network and the link only
    // when the card's root has devlink.txt (development). Launched, everything is as for any machine
    bool standalone;
    // RaspMetal (MetalNext's): Esc is the machine's key in a game (the Next's BREAK): only F12
    // (or a pad's Home) opens the menu, and the keyboard's exit gesture is F12 held 1 s. In the menu and the picker Esc
    // still goes back
    bool esc_own;
    // RaspMetal (MetalNext): the machine's own screens (emu_ui.h: an outer screen in place of the
    // picker, the inner menu's look, the progress notice), or NULL for emu_screens.cpp's
    const struct emu_ui *ui;
    // RaspMetal: with ui = &emu_outer_ui, the machine's description for every machine's own screens
    // (emu_outer.h: its name, decoration, lists, ABOUT, CONTROLS), or NULL
    const struct emu_outer *outer;
    // RaspMetal: NETWORK, the launcher's page whole (Wi-Fi, JOIN, FORGET: MetalNext's); 0 the emulators' (the
    // connection, the clock, the file server)
    int net_full;
    // RaspMetal: the inner menu's machine rows. menu_caps: EMU_CAP_* now (the states, RESET's
    // two kinds, the NMI and DRIVE buttons); button: one of EMU_BUTTON_* pressed. NULL: none
    int (*menu_caps)(void);
    void (*button)(int which);
    // RaspMetal (MetalNext): the frame holds each of the game's pixels as two halves (the Next's 640-wide modes:
    // the 80-column tilemap, Layer 2's 640 x 256, Timex hi-res): screen_width counts halves, up to 2 * EMU_HALF_W, and
    // every PICTURE and PIXELS value draws the frame at the size of half that width
    bool half_pixels;
    // RaspMetal: the sound's gain on HDMI and on composite (the jack), 1 to 8, 0 as 1,
    // with rmsound's soft limiter above three quarters of full scale (MetalNext: 2 and 4; its mix leaves room for all
    // three AY chips at once, so its games are quiet)
    uint8_t sound_gain_hdmi, sound_gain_tv;
    // RaspMetal: the OSD's line of the machine's own ("NEXT", "14MHz"), asked once a second; false or
    // NULL: none
    bool (*osd_line)(char *label, size_t label_n, char *value, size_t value_n);
    // RaspMetal: the machine's version for ABOUT's technical page ("0.5.3 test 12"); NULL: the
    // outer screen's (emu_outer_t's version), else the build only
    const char *version;
    // RaspMetal: VIDEO CROP's default on HDMI 720p and 1080p for a machine taller than
    // 240 rows: the rows shown (270, 256, 240, 216); 0 or another number: NONE, every row
    int crop_rows;
    // RaspMetal: the game ended by itself (MetalNext: a program from GAMES gone back to
    // NextZXOS, which has no card in quick mode): asked after each frame; true stops it as EXIT TO MENU does, the outer screen's
    // message the game's name and why ("went back to NextZXOS"). NULL: never
    bool (*ended)(char *why, size_t n);
    // RaspMetal: files of the machine's the card lacks and the catalog may
    // list (its entry's `file` lines: METALSTATION's BIOS): asked once a boot, in the outer screen with the network up; the
    // progress screen's heading ("DOWNLOADING THE BIOS") if it wants them fetched, NULL if the card has them. NULL: never.
    // Needs the app built with EMU_CATALOG_FILES (rmhttps, rmcatalog, Mbed TLS)
    const char *(*files_wanted)(void);
    const char *files_done;             // the outer screen's line once they arrived ("BIOS downloaded"); NULL: "N files downloaded"
    // RaspMetal: rows of the machine's own after `setting` (METALDORE's JOYSTICK SWAP), shown after
    // it in the in-game menu and SETTINGS, each kept in settings.txt (the machine's first row as setting=, the n-th as
    // setting<n>=); up to EMU_MACHINE_ROWS with `setting`. NULL: none
    const emu_setting_t *more_settings;
    int more_settings_n;
    // RaspMetal (METALZX and METALCPC): F1 to F11 are the machine's (ESPectrum's and CPCESP's own keys): the
    // platform's F6 VIDEO CROP, F7 VIDEO SCALING and F11 OSD shortcuts are off in a game (the menu's rows stay)
    bool fkeys_own;
    // RaspMetal (METALCOUPE): with fkeys_own, F11 still the platform's OSD (the SAM has F0 to F9 only)
    bool f11_osd;
    // RaspMetal (METALDRIVE): why the last load failed, for the picker's message, or NULL ("Not a game for this machine")
    const char *(*load_error)(void);
    // RaspMetal (METALSTATION): a picture of any size that changes as the game runs (rgb32): this frame's, up to
    // picture_max_w x picture_max_h, the framebuffer's rows of `pitch` bytes. Always the TV's 4:3: on HDMI the HVS scales it
    // (the CPU if it can't), on composite the CPU, 640 samples across. NULL: screen_width and screen_height
    void (*picture_size)(int *w, int *h);
    int picture_max_w, picture_max_h;
    // RaspMetal (METALSTATION): a game of several discs: how many and which is in (from 0); insert puts another in, the game
    // told as a console's lid tells it; false: it couldn't. The menu's DISC row (left and right choose, Enter inserts) while there is more than one
    int (*discs)(int *current);
    bool (*insert_disc)(int disc);
    // RaspMetal (METALNESS's disks): the row's name ("DISK"; NULL: "DISC") and a disc's ("SIDE B"; NULL: "2 of 4")
    const char *disc_title;
    const char *(*disc_label)(int disc);
    // RaspMetal (METALNESS): the extension the loaded game's battery RAM is kept under (a disk's changes, ".dsv", apart from a
    // cartridge's of the same name); NULL: ".sav"
    const char *(*battery_ext)(void);
} emu_machine_t;

enum { EMU_CAP_STATES = 1, EMU_CAP_RESET_KINDS = 2, EMU_CAP_NMI = 4, EMU_CAP_DRIVE = 8 };
enum { EMU_BUTTON_NMI, EMU_BUTTON_DRIVE, EMU_BUTTON_SOFT_RESET, EMU_BUTTON_HARD_RESET };

#define EMU_RGB_W      352              // RaspMetal: the widest 32-bit game (rgb32): METALZX's PAL picture, 352
#define EMU_HALF_W     360              // RaspMetal: the widest half-pixel game, in pixels (the Next's 360)

const emu_machine_t *emu_machine(void);
uint8_t *emu_framebuffer(void);         // EMU_SCREEN_H rows (or screen_height) of machine->pitch bytes, pixel 0 at overdraw

/* ---------------------------------------------------------------- what the glue calls */

// These bytes' colours changed (machine->color_rgb or ->color): their entries are rebuilt
esp_err_t video_update_colors(const uint8_t *bytes, int n);

// The ESP32's screens' colours, 192-199, for glue that fills borders with them (the Game Gear's)
enum { C_BLACK = 192, C_DGREY, C_GREY, C_LGREY, C_WHITE, C_RED, C_GREEN, C_BLUE };

uint32_t emu_crc32(uint32_t crc, const uint8_t *buf, size_t len);       // zlib's

// RaspMetal: every key as HID usages (keyboard page; the modifiers as 0xE0-0xE7), as rminput's
// GetKeyUsages: bit u of held while usage u is down, of pressed if it went down since the last call
void emu_key_usages(uint8_t held[32], uint8_t pressed[32]);
// RaspMetal: the mice's movement and wheel since the last call, the buttons held (1 left, 2 right,
// 4 middle); false if there is no mouse
bool emu_mouse(int *dx, int *dy, int *wheel, unsigned *buttons);
// RaspMetal: the local time, in the settings' zone; false while none is known (the board has no clock:
// NTP once the network is up, or the time the launcher handed over: rmclock). struct tm only declared: <time.h> here
// would pull in newlib's <sys/types.h>, whose typedef of uint breaks gpgx's uint macro in md.c (included first)
struct tm;
bool emu_local_time(struct tm *now);
// RaspMetal: a long piece of work inside load (MetalNext making its base): a screen with a heading, a line, a
// progress bar (percent), the step and a detail under it, a footer, drawn and shown at once; call it every few
// tenths of a second
typedef struct { const char *heading, *line, *step, *detail, *footer; int percent; } emu_progress_t;
void emu_progress(const emu_progress_t *progress);
// RaspMetal (MetalNext's card images made and resized, cancelled): whether Esc (a pad's B) went
// down since the last call, during such a piece of work; the input read at most every 50 ms, so call it as often as
// convenient. Other keys pressed meanwhile are dropped
bool emu_progress_cancel(void);
// RaspMetal (zepto8): this boot's display rate, 50 or 60: a 60 Hz machine on a 50 Hz display runs a frame a field
// (slower), and a machine whose sound keeps its own time (zepto8's) makes a field's worth of samples
int emu_display_hz(void);
// RaspMetal: false while the platform runs a frame it won't show (the first of the two a 60 Hz
// machine runs in one refresh at its own rate on a 50 Hz display): the machine may leave its picture undrawn (all else
// as usual: the frame's sound and state)
bool emu_frame_shown(void);
// RaspMetal (METALSTATION): what drawing the picture took lately, in microseconds: time a machine working ahead in the
// frame's end must leave
unsigned emu_draw_us(void);

// RaspMetal (METALNESS): a short notice over the game, as F7's (HDMI): "DISK", "SIDE B"
void emu_toast(const char *title, const char *value);

// RaspMetal: a player's pad (0 the first) with its analog controls, through its map (REMAP): the sticks
// -128 to 127 (right and down positive), the triggers 0 to 255, the buttons by their place (A south, B east, X west,
// Y north); false: no pad
enum { EMU_ANALOG_A = 1, EMU_ANALOG_B = 2, EMU_ANALOG_X = 4, EMU_ANALOG_Y = 8, EMU_ANALOG_LB = 0x10, EMU_ANALOG_RB = 0x20,
       EMU_ANALOG_SELECT = 0x40, EMU_ANALOG_START = 0x80, EMU_ANALOG_L3 = 0x100, EMU_ANALOG_R3 = 0x200, EMU_ANALOG_UP = 0x400,
       EMU_ANALOG_DOWN = 0x800, EMU_ANALOG_LEFT = 0x1000, EMU_ANALOG_RIGHT = 0x2000 };
typedef struct { int8_t lx, ly, rx, ry; uint8_t lt, rt; uint32_t buttons; } emu_analog_t;
bool emu_pad_analog(int player, emu_analog_t *pad);
bool emu_pad_rumble(int player, unsigned ms);   // false: no pad, or one that doesn't rumble (rminput's Rumble)
bool emu_pad_rumble_weak(int player, unsigned ms);      // the same with the weak motor (METALSTATION)

/* ---------------------------------------------------------------- the Pi's entry point */

// From the kernel's main (): runs the platform with this machine; returns how the kernel ends
// (0: halt, 1: reboot, as Circle's samples' TShutdownMode)
int emu_platform_run(const emu_machine_t *machine);

#ifdef __cplusplus
}
#endif

#endif
