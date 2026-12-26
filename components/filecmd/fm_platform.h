// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// File Commander's platform: what fm.c (the port of the ESP32 version's) needs from the machine
// it runs on, in place of the ESP32's cvbs_ui, sdcard, launch, NVS, FreeRTOS and input.c. Two machines
// provide it: the Pi's host (fmhost.cpp: the filecmd app's kernel and MetalNext's FILES run it) and the PC's draft
// program (apps/filecmd/host/draft.cpp). What both draw with is shared: fmscreen.cpp (the cells, the modes, the
// canvas) and fmkeys.cpp (keys by name).
#ifndef FM_PLATFORM_H
#define FM_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- time, the log */
int64_t fmp_us(void);                           // microseconds since the start
void fmp_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* ---------------------------------------------------------------- the screen (fmscreen.cpp)
 * A canvas of cells in the current mode (F11). fm.c draws cells and fills into it; fmp_present() puts
 * what changed on the screen. The modes depend on this boot's output: HDMI 720p or 1080p, three text
 * sizes each; composite, 72 or 48 columns in colour or greys. */
typedef struct {
    int cw, ch;                                 // a cell, in canvas pixels
    int cols, rows;                             // the grid
    int x0, y0;                                 // the grid's top left on the canvas
    int width, height;                          // the canvas
    bool mono;                                  // greys: a selection is marked '*'
    const char *name;                           // "Normal", "Small", "Large"; composite's "72 columns, colour"
} fmp_layout_t;

int fmp_modes(void);                            // F11's modes on this output
int fmp_mode(void);
void fmp_set_mode(int mode);                    // switched and saved; the canvas is cleared
void fmp_get_layout(fmp_layout_t *l);
// A character (code page 850, FatFs's; 0x01 and 0x02 the double-vertical tees, below 0x20 a few
// symbols) at canvas pixels, in two of the 16 colours (FMP_C_*)
void fmp_cell(int px, int py, uint8_t ch, int fg, int bg);
void fmp_fill(int px, int py, int w, int h, int colour);
void fmp_present(void);                         // what changed, onto the screen (and the link's `fm`)

// The colours: the ESP32 version's launcher palette (cvbs_ui.h), which the Pi's launcher has too
enum { FMP_C_BLACK, FMP_C_DIM, FMP_C_GREY, FMP_C_LIGHT, FMP_C_WHITE, FMP_C_BAND,
       FMP_C_P1, FMP_C_P2, FMP_C_P3, FMP_C_P4, FMP_C_P5,
       FMP_C_AMBER, FMP_C_YELLOW, FMP_C_GREEN, FMP_C_CYAN, FMP_C_RED, FMP_C_COUNT };

#define FMP_CH_TEE_RIGHT 0x01                   // ╟: code page 437's 0xC7, a letter in 850
#define FMP_CH_TEE_LEFT  0x02                   // ╢: 437's 0xB6

extern const uint16_t fmp_cp850[128];           // code page 850's 0x80-0xFF as Unicode

/* ---------------------------------------------------------------- input
 * The keyboards and the pads as one queue, as the ESP32's input.c: a key with its modifiers (HID
 * usage; 0x11 Ctrl, 0x22 Shift, 0x04 the left Alt, as the ESP32's ps2kbd bits), or a pad's input.
 * Keys held repeat; the d-pad repeats after 400 ms every 100 ms. */
enum { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_OK, PAD_BACK, PAD_SCAN, PAD_PAGE_L, PAD_PAGE_R, PAD_VIDEO,
       PAD_SORT, PAD_HOME, PAD_COUNT };     // d-pad, A or Start, B, Y, L1, R1, Select, X, Home

typedef struct {
    int type;                                   // UI_IN_KEY, UI_IN_MOUSE
    int key;                                    // a HID usage (a key), 0 for a pad
    uint8_t mods;
    int pad;                                    // PAD_* (a pad), -1 for a key
    int ch;                                     // a character typed as it is (the link's `fm type`), 0: none
    int mx, my;                                 // UI_IN_MOUSE: the pointer's cell (the grid's column, row)
    int mbuttons;                               // its buttons held: 1 left, 2 right, 4 middle
    int mwheel;                                 // the wheel's steps since the last (up positive)
} ui_input_t;
#define UI_IN_KEY 0
#define UI_IN_MOUSE 1

bool ui_input(ui_input_t *in, int wait_ms);     // the next input, waiting at most wait_ms
void ui_unget(const ui_input_t *in);            // back to the queue's front

/* ---------------------------------------------------------------- the keyboard's layout (fmkeys.cpp)
 * A key with its modifiers as the characters it types (Unicode; \r, \t, 8 Backspace, 27 Esc, 127
 * Delete), up to two (a dead key and a letter it doesn't combine with): the US layout, or Spain's with
 * its dead keys and AltGr (the right Alt, 0x40). Returns how many. */
int fmp_key_chars(int key, uint8_t mods, int out[2]);
int fmp_keyboard(void);                         // 0 US, 1 Spanish
void fmp_set_keyboard(int layout);

/* ---------------------------------------------------------------- the card, settings, leaving */
#define FMP_VOLUME "SD:"                        // the card's FatFs volume
bool fmp_card_ready(void);
const char *fmp_card_name(void);                // "SD card"
// The boot files' protection (rmfiles' rule): 0 none, 1 the firmware's (never changed), 2 a boot
// file (asked first), 3 the Wi-Fi keys (not shown). path: on the card, "/config.txt"
int fmp_protection(const char *path);
uint8_t fmp_load_u8(const char *key, uint8_t def);     // the card's settings.txt, "filecmd_<key>"
void fmp_save_u8(const char *key, uint8_t value);
void fmp_get_setting(const char *key, char *out, size_t len);   // a card-wide setting ("keyboard"), "" if none
void fmp_set_setting(const char *key, const char *value);
void fmp_exit(void);                            // left: filecmd back to the launcher (does not return), MetalNext
                                                // back to its own screens (returns, and fm_run returns)

/* ---------------------------------------------------------------- SD images
 * A disk image file on the card (the Next's .img) opened as a folder: mounted as a FatFs volume of its own, slot 0
 * on FMP_IMAGE_VOLUME0, slot 1 on FMP_IMAGE_VOLUME1 (one in each panel at most). path: the image's FatFs path
 * on the card ("SD:/ZXNEXT/nextzxos.img"); false, why saying why, if it can't be read or holds no FAT volume. Its
 * file must not change while open. */
#define FMP_IMAGES 2
#define FMP_IMAGE_VOLUME0 "SD2:"
#define FMP_IMAGE_VOLUME1 "FD:"
bool fmp_image_open(int slot, const char *path, char *why, size_t len);
void fmp_image_close(int slot);                 // unmounted (FatFs's writes are in it already)

/* ---------------------------------------------------------------- video modes (F12)
 * This output's modes (HDMI: 720p and 1080p at 50 and 60 Hz; composite: the four standards,
 * progressive or interlaced), the one showing now; choosing one may reboot into File Commander, and
 * rmvideo's question follows ("Enter to keep it"), drawn by the platform over the screen. */
int fmp_video_modes(const char **names, int max, int *current);
void fmp_video_choose(int index);
const char *fmp_video_name(void);               // "HDMI 720p50", "composite PAL 288p"

/* ---------------------------------------------------------------- fm.c's own */
void fm_run(void);                              // the file manager, until it is left (F10)
void fm_leave(void);                            // from the platform, inside a step: leave as at F10 (Home held)
void fm_state(char *out, size_t len);           // the link's `fm`: the state, one line

#ifdef __cplusplus
}
#endif

#endif
