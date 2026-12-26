// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
/*
 * File Commander's file manager, after Midnight Commander: two panels on the microSD card,
 * mc's keys and colours. Ported from the ESP32-P4 launcher's fm.c (the ESP32-P4 version) to this
 * composite screen, first inside the launcher, then here with PSRAM (phases 1 and 2).
 * Batches as on the P4: browsing; operations (copy, move, new folder, delete, folder
 * sizes); the viewer and quick view; the editor, after mcedit (F4, Shift-F4).
 *
 * RASPMETAL: ported again, from the ESP32 version's firmware/filecmd/main/fm.c at 4271b9b, to
 * the Raspberry Pi (apps/filecmd) and to the PC (the drafts, host/draft.cpp), through fm_platform.h.
 * What differs from the ESP32's:
 * - The grid's cells are drawn by the platform (fmscreen.cpp) in the mode's font and size: on HDMI
 *   F11 cycles three text sizes (720p 128 x 36, 160 x 45, 80 x 22; 1080p 120 x 33, 160 x 45, 80 x 22),
 *   on composite the ESP32's four modes (72 or 48 columns, colour or greys), each saved for its output
 *   in the card's settings.txt. 26 rows at 60 Hz, 30 in PAL. F12 lists this output's video modes
 *   (HDMI 720p/1080p at 50/60 Hz, composite's standards and scans), the app's own (rmvideo).
 * - Code page 850 (Circle's FatFs) in place of 437: names and the viewer's bytes in it; the panels'
 *   double-vertical tees, which 850 lacks, as FMP_CH_TEE_*.
 * - No PSRAM: big limits in ordinary memory (65536 entries a panel, 1 MB viewer window, 64 MB in the
 *   editor), no bounce buffer, larger copy chunks; f_expand is not in Circle's FatFs.
 * - The card is FatFs's "SD:" volume, shown as SD:/...; an app's folder shows its info.txt (title, kind)
 *   in the info panel, as the ESP32 showed an app image's description; .img files are the apps.
 * - Leaving (F10, the menu, a pad's Home held 2 s, Select + Start held 1 s) goes where the platform says: the
 *   filecmd app back to the launcher, MetalNext back to its own screens (FILES).
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "rmfatfs.h"                    // RASPMETAL: Circle's FatFs (its DIR named FATFS_DIR, as IDF's FF_DIR)
#define FF_DIR FATFS_DIR
#include "fm_platform.h"

// Text cut to its buffer is intended here (cells on screen, bounded paths: FatFs refuses a path that
// was cut, and the error is shown)
#pragma GCC diagnostic ignored "-Wformat-truncation"

#define FM_LOG(...) fmp_log(__VA_ARGS__)
#define CARD_ROOT FMP_VOLUME            // RASPMETAL: paths shown as "SD:/APPS"

#define MAXCOLS 164                     // RASPMETAL: 160 columns and the key bar's two more
#define MAXROWS 48
#define PATHLEN 256
#define CHUNK (512 * 1024)              // RASPMETAL: the copies' reads and writes
#define BOUNCE (64 * 1024)              // RASPMETAL: a search's and go to line's pieces (no PSRAM to bounce from)

// mc's colours on the launcher's palette (fm_platform.h's, cvbs_ui.h's on the ESP32)
#define K_BLACK FMP_C_BLACK
#define K_BLUE FMP_C_BAND
#define K_CYAN FMP_C_CYAN
#define K_RED FMP_C_RED
#define K_LGREY FMP_C_LIGHT
#define K_DGREY FMP_C_DIM
#define K_LGREEN FMP_C_GREEN
#define K_LCYAN FMP_C_CYAN
#define K_LRED FMP_C_RED
#define K_YELLOW FMP_C_YELLOW
#define K_WHITE FMP_C_WHITE

// The pads' inputs as the P4's buttons
#define BTN(n) (1u << (n))
#define B_UP BTN(PAD_UP)
#define B_DOWN BTN(PAD_DOWN)
#define B_LEFT BTN(PAD_LEFT)
#define B_RIGHT BTN(PAD_RIGHT)
#define B_A BTN(PAD_OK)
#define B_B BTN(PAD_BACK)
#define B_X BTN(PAD_SORT)
#define B_Y BTN(PAD_SCAN)
#define B_HOME BTN(PAD_HOME)
#define B_LB BTN(PAD_PAGE_L)
#define B_RB BTN(PAD_PAGE_R)

// HID usages
#define KEY_ESC 0x29
#define KEY_SPACE 0x2C
#define KEY_F(n) (0x3A + (n) - 1)
#define KEY_INS 0x49
#define KEY_HOME 0x4A
#define KEY_PGUP 0x4B
#define KEY_DEL 0x4C
#define KEY_END 0x4D
#define KEY_PGDN 0x4E
#define KEY_RIGHT 0x4F
#define KEY_LEFT 0x50
#define KEY_DOWN 0x51
#define KEY_UP 0x52
#define KEY_KPSTAR 0x55
#define KEY_KPMINUS 0x56
#define KEY_KPPLUS 0x57

/* ---------- the grid ---------- */

static int COLS, ROWS, CW, CH, X0, Y0;  // by the font
static int KBX;                         // cells the key bar's row reaches into each margin
static int PW, LROWS, NAME_W;           // panel width, listing rows, the full listing's name column
static bool s_dates;                    // the full listing has a date column (wide panels only)
static fmp_layout_t s_lay;              // RASPMETAL: the mode's layout (fm_platform.h)
static uint8_t *g_ch, *g_at, *g_dirty;  // MAXCOLS x MAXROWS: character, colours (fg << 4 | bg), changed (bits)

#define R_SEP (ROWS - 4)                // the panels' separator row
#define R_STAT (ROWS - 3)               // their status line
#define R_BOT (ROWS - 2)                // their bottom border
#define R_KEYS (ROWS - 1)               // the function keys

// The grid of the mode shown (RASPMETAL: the platform's layout, fmscreen.cpp; the cells drawn there)
static void set_frame(void)
{
    fmp_get_layout(&s_lay);
    CW = s_lay.cw;
    CH = s_lay.ch;
    COLS = s_lay.cols > MAXCOLS - 2 ? MAXCOLS - 2 : s_lay.cols;
    ROWS = s_lay.rows > MAXROWS ? MAXROWS : s_lay.rows;
    X0 = s_lay.x0;
    Y0 = s_lay.y0;
    // the key bar one cell wider at each end: in 48 columns 50 cells, room for four letters a key;
    // RASPMETAL: where the margins have room
    KBX = X0 >= CW && s_lay.width - X0 - COLS * CW >= CW ? 1 : 0;
    PW = COLS / 2;
    LROWS = ROWS - 6;
    s_dates = PW - 2 - 17 >= 16;
    NAME_W = PW - 2 - (s_dates ? 17 : 8);
}

// A row's columns: the key bar's reach KBX cells further on each side. Columns count from the grid's
// left on every row, so a box over the key bar lines up with the rows above.
static int row_lo(int y) { return y == R_KEYS ? -KBX : 0; }
static int row_hi(int y) { return y == R_KEYS ? COLS + KBX : COLS; }
static int cell(int x, int y) { return y * MAXCOLS + x + KBX; }

// RASPMETAL: the mouse's pointer (R9): an inverted cell, as gpm's on the Linux console; shown once the
// mouse moves, gone when a key is typed
static int s_ptr_x = -100, s_ptr_y = -100;
static bool s_ptr_on;

static void ptr_mark(void)
{
    if (s_ptr_on && s_ptr_y >= 0 && s_ptr_y < ROWS && s_ptr_x >= row_lo(s_ptr_y) && s_ptr_x < row_hi(s_ptr_y)) {
        const int k = cell(s_ptr_x, s_ptr_y);
        g_dirty[k >> 3] |= 1 << (k & 7);
    }
}

static void ptr_set(bool on, int x, int y)
{
    ptr_mark();
    s_ptr_on = on;
    s_ptr_x = x;
    s_ptr_y = y;
    ptr_mark();
}

// A row's margins: the edge cells' colours (the panels' frame, the bars), or one colour (the viewer's
// and the editor's text rows: a cursor or a match at column 0 stays in its cell)
static uint8_t s_margin[MAXROWS];       // 0xFF: the edge cells'

static void row_margin(int y, uint8_t c)
{
    if (y < 0 || y >= ROWS || s_margin[y] == c) return;
    s_margin[y] = c;
    const int lo = cell(row_lo(y), y), hi = cell(row_hi(y) - 1, y);
    g_dirty[lo >> 3] |= 1 << (lo & 7);                  // drawn again, with the margins
    g_dirty[hi >> 3] |= 1 << (hi & 7);
}

static void cell_draw(int x, int y)
{
    const int i = cell(x, y), lo = row_lo(y), hi = row_hi(y);
    uint8_t fg = g_at[i] >> 4, bg = g_at[i] & 15;
    const uint8_t mc = s_margin[y] != 0xFF ? s_margin[y] : bg;
    const int px = X0 + x * CW, py = Y0 + y * CH;
    if (x == lo) fmp_fill(0, py, X0 + lo * CW, CH, mc);
    if (x == hi - 1) fmp_fill(X0 + hi * CW, py, s_lay.width - X0 - hi * CW, CH, mc);
    if (s_ptr_on && x == s_ptr_x && y == s_ptr_y) {     // RASPMETAL: the pointer, inverted
        const uint8_t t = fg;
        fg = bg;
        bg = t != bg ? t : K_WHITE;
    }
    fmp_cell(px, py, g_ch[i], fg, bg);
}

static void grid_flush(void)
{
    for (int y = 0; y < ROWS; y++) {
        for (int x = row_lo(y); x < row_hi(y); x++) {
            const int k = cell(x, y);
            if (g_dirty[k >> 3] & (1 << (k & 7))) {
                g_dirty[k >> 3] &= ~(1 << (k & 7));
                cell_draw(x, y);
            }
        }
    }
}

// Everything again (a new font): every cell drawn at the next flush, the frame outside the grid in the
// bands' colours
static void grid_reset(void)
{
    memset(g_ch, ' ', MAXCOLS * MAXROWS);
    memset(g_at, K_BLACK, MAXCOLS * MAXROWS);
    memset(g_dirty, 0xFF, MAXCOLS * MAXROWS / 8);
    memset(s_margin, 0xFF, sizeof(s_margin));
    fmp_fill(0, 0, s_lay.width, Y0, K_BLUE);
    fmp_fill(0, Y0, s_lay.width, s_lay.height - Y0, K_BLACK);
}

// n cells from column x, row y: the bytes of s, then spaces
static void put(int x, int y, const char *s, int n, int fg, int bg)
{
    if (y < 0 || y >= ROWS) return;
    const int lo = row_lo(y), hi = row_hi(y);
    for (int i = 0; i < n && x < hi; i++, x++) {
        const uint8_t ch = *s ? (uint8_t)*s++ : ' ';
        if (x < lo) continue;
        const int k = cell(x, y);
        const uint8_t at = (uint8_t)(fg << 4 | bg);
        if (g_ch[k] != ch || g_at[k] != at) {
            g_ch[k] = ch;
            g_at[k] = at;
            g_dirty[k >> 3] |= 1 << (k & 7);
        }
    }
}

static void putc_(int x, int y, uint8_t ch, int fg, int bg)
{
    char s[2] = {(char)ch, 0};
    put(x, y, s, 1, fg, bg);
}

static void fill_row(int x, int y, int n, uint8_t ch, int fg, int bg)
{
    for (int i = 0; i < n; i++) putc_(x + i, y, ch, fg, bg);
}

/* ---------- state ---------- */

enum { SORT_NAME, SORT_EXT, SORT_DATE, SORT_SIZE };
static const char *const k_sort_names[] = {"name", "extension", "date", "size"};

typedef struct {
    char *name;                         // in the panel's arena, code page 437
    uint32_t size;
    uint16_t fdate, ftime;
    uint8_t attr;                       // AM_*
    bool sel;
    int64_t dsize;                      // a folder's size once counted (Ctrl-Space), else -1
} ent_t;

typedef struct {
    char dir[PATHLEN];                  // on the card: "/" or "/APPS"
    ent_t *ent;
    char *arena;
    size_t used;
    int n, cur, top;
    bool truncated, brief, rev;
    int sort;
    int nsel;
    uint64_t selbytes;
} panel_t;

static panel_t s_p[2];
static bool s_tree[2];                  // RASPMETAL: a panel showing the tree (R7)
static int s_tcur[3], s_ttop[3];        // the trees' cursors and first rows: the panels', the box's
static bool s_dirs_set;                 // the panels' folders are kept from one visit to the next
static int s_act;                       // the active panel
static bool s_on, s_info, s_qview, s_hidden;  // s_info / s_qview: what the inactive panel shows
static bool s_busy;                     // an operation runs: present() does not wait for keys
static int s_drive = -1;
static uint64_t s_total, s_free;        // the card, refreshed after loads and operations
static uint64_t s_itotal[FMP_IMAGES], s_ifree[FMP_IMAGES];  // RASPMETAL: each open SD image's
static char s_img[FMP_IMAGES][PATHLEN]; // RASPMETAL: the SD images open as folders, card paths, or ""
static const char *const s_ivol[FMP_IMAGES] = {FMP_IMAGE_VOLUME0, FMP_IMAGE_VOLUME1};
static char s_qs[40];                   // quick search
static int s_qsn;
static char s_msg[80];
static int s_msg_col;
static int64_t s_msg_until;
static FIL *s_in, *s_out;               // their sector buffers each: not on the stack (s_out for copies)
static int *s_idx;                      // s_ent_max: the entries an operation works on
static uint8_t *s_bounce;               // BOUNCE bytes, internal
static int s_ent_max;                   // entries a panel holds, and its names' room
static size_t s_arena;
static size_t s_vwin;                   // the viewer's window

// RASPMETAL: one kind of memory on the Pi and the PC (the ESP32's internal RAM and PSRAM)
static void *ram(size_t n)
{
    return calloc(1, n);
}

static void *big(size_t n)
{
    return calloc(1, n);
}

// f_read() into any memory (on the ESP32, into PSRAM through an internal buffer; RASPMETAL: straight)
static FRESULT read_any(FIL *f, uint8_t *dst, UINT n, UINT *br)
{
    return f_read(f, dst, n, br);
}

// RASPMETAL: an app's folder (APPS/<slot>) holds info.txt, the launcher's text for it: its title and
// kind ("title Nick", "kind game"), shown in the info panel as the ESP32 showed an app image's
// description; false if there is none
typedef struct {
    char title[64], kind[16];
} app_info_t;

static bool read_app_info(const char *fpath_dir, app_info_t *info)
{
    char path[PATHLEN + 300];
    snprintf(path, sizeof(path), "%s/info.txt", fpath_dir);
    FIL *f = malloc(sizeof(FIL));
    if (!f || f_open(f, path, FA_READ) != FR_OK) {
        free(f);
        return false;
    }
    info->title[0] = info->kind[0] = 0;
    char line[160];
    while (f_gets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "title ", 6)) strlcpy(info->title, line + 6, sizeof(info->title));
        else if (!strncmp(line, "kind ", 5)) strlcpy(info->kind, line + 5, sizeof(info->kind));
    }
    f_close(f);
    free(f);
    return info->title[0] != 0;
}

/* ---------- input ---------- */

typedef struct {
    uint8_t keys[16];                   // HID usages pressed (or repeated) since the last read
    int nkeys;
    uint32_t btn;                       // pad inputs pressed (B_*)
    bool ctrl, shift, alt;
    bool mouse;                         // RASPMETAL: the mouse (R9): it moved, or a button
    int mx, my;                         // the pointer's cell
    int mclick;                         // buttons pressed now: 1 left, 2 right, 4 middle
    bool mdouble;                       // a left double click (400 ms, the same cell)
} in_t;

static int s_mbuttons;                  // the mouse's buttons held at its last input
static int64_t s_mclick_us;
static int s_mclick_x, s_mclick_y;
static int s_kbx[13], s_kbn;            // the key bar's keys: where each starts, as last drawn

static int s_chars[32];                 // typed characters
static int s_ch_r, s_ch_w;
static uint8_t s_mods;

// RASPMETAL: a key's characters come from the platform's layout (fmkeys.cpp: US, as the ESP32's
// hid_char() here, or Spain's with its dead keys and AltGr; R15)
static void push_char(int c)
{
    if (c >= 0 && (s_ch_w + 1) % 32 != s_ch_r) {
        s_chars[s_ch_w] = c;
        s_ch_w = (s_ch_w + 1) % 32;
    }
}

/* ---------- F11, F12, the toast ---------- */

static char s_toast[48];
static int64_t s_toast_until;

static void draw_box(int x, int y, int w, int h, const char *title, int fg, int bg);

// A short note in the middle of the screen for 2 s, over whatever is shown (present() draws it)
static void toast(const char *text)
{
    strlcpy(s_toast, text, sizeof(s_toast));
    s_toast_until = fmp_us() + 2000000;
}

static void draw_toast(void)
{
    if (!s_toast[0] || fmp_us() >= s_toast_until) return;
    const int n = (int)strlen(s_toast), w = n + 6, x = (COLS - w) / 2, y = (ROWS - 3) / 2;
    draw_box(x, y, w, 3, "", K_BLACK, K_CYAN);
    put(x + 3, y + 1, s_toast, n, K_BLACK, K_CYAN);
}

// F11: the next mode of this output (RASPMETAL: the platform's; on composite 72 columns colour -> 72
// grey -> 48 colour -> 48 grey as on the ESP32; on HDMI the three text sizes);
// every cell is drawn again, the mode is saved
static void next_mode(void)
{
    fmp_set_mode((fmp_mode() + 1) % fmp_modes());
    set_frame();
    grid_reset();
    toast(s_lay.name);
    FM_LOG("fm_mode %d (%s): %d x %d", fmp_mode(), s_lay.name, COLS, ROWS);
}

// F12 (RASPMETAL): this output's video modes in a list, the one showing chosen; Enter switches (the
// ESP32 cycled its standards at once; here a mode may need a boot, and rmvideo then asks "Enter keeps
// it"). Below, after popup().
static void video_menu(void);

// What came since the last read, without waiting. F11 and F12 act at once, wherever they come.
// RASPMETAL: one input a call, so keys typed (or sent by the link) faster than the frames are taken in
// order, each with the screen as the one before left it (the ESP32 took all that had come: a command
// key could act before the letters of a quick search typed ahead of it)
static void read_in(in_t *in)
{
    memset(in, 0, sizeof(*in));
    ui_input_t e;
    if (ui_input(&e, 0)) {
        if (e.type == UI_IN_MOUSE) {                    // RASPMETAL: the mouse (R9)
            in->mouse = true;
            in->mx = e.mx;
            in->my = e.my;
            in->mclick = e.mbuttons & ~s_mbuttons;
            s_mbuttons = e.mbuttons;
            ptr_set(true, e.mx, e.my);
            if (in->mclick & 1) {
                const int64_t now = fmp_us();
                in->mdouble = now - s_mclick_us < 400000 && e.mx == s_mclick_x && e.my == s_mclick_y;
                s_mclick_us = in->mdouble ? 0 : now;
                s_mclick_x = e.mx;
                s_mclick_y = e.my;
                for (int i = 0; e.my == R_KEYS && i < s_kbn; i++) {     // a key bar's label: its key
                    if (e.mx < s_kbx[i] || e.mx >= s_kbx[i + 1]) continue;
                    in->mclick = 0;
                    if (i == 10) next_mode();
                    else if (i == 11) video_menu();
                    else in->keys[in->nkeys++] = (uint8_t)KEY_F(i + 1);
                    break;
                }
            }
            const int steps = e.mwheel < 0 ? -e.mwheel : e.mwheel;
            for (int k = 0; k < steps * 3 && k < 6; k++)  // the wheel: Up or Down, three a step
                ui_unget(&(ui_input_t){.type = UI_IN_KEY, .key = e.mwheel > 0 ? KEY_UP : KEY_DOWN, .pad = -1});
            goto mods;
        }
        if (s_ptr_on) ptr_set(false, s_ptr_x, s_ptr_y);  // RASPMETAL: a key or a pad: no pointer
        if (e.pad >= 0) {
            in->btn |= BTN(e.pad);
            goto mods;
        }
        s_mods = e.mods;
        if ((e.key == KEY_F(11) || e.key == KEY_F(12)) && !(e.mods & 0x15)) {
            if (e.key == KEY_F(11)) next_mode();
            else video_menu();
            goto mods;
        }
        if (e.ch) {                                     // RASPMETAL: a character as it is (the link's)
            push_char(e.ch);
            goto mods;
        }
        if (in->nkeys < (int)sizeof(in->keys)) in->keys[in->nkeys++] = (uint8_t)e.key;
        int cs[2];
        const int n = fmp_key_chars(e.key, e.mods, cs);
        for (int i = 0; i < n; i++) push_char(cs[i]);
    }
mods:
    in->ctrl = s_mods & 0x11;
    in->shift = s_mods & 0x22;
    in->alt = s_mods & 0x04;                            // right Alt is AltGr on ES keyboards
}

static bool kp(const in_t *in, uint8_t key)
{
    for (int i = 0; i < in->nkeys; i++)
        if (in->keys[i] == key) return true;
    return false;
}

// Pressed: the keyboard's own repeat and the pads' come as more presses
static bool rep(const in_t *in, uint8_t key, uint32_t btn)
{
    return (key && kp(in, key)) || (in->btn & btn);
}

static int getch(void)
{
    if (s_ch_r == s_ch_w) return -1;
    const int c = s_chars[s_ch_r];
    s_ch_r = (s_ch_r + 1) % 32;
    return c;
}

static void flush_input(void)
{
    ui_input_t e;
    while (ui_input(&e, 0)) {}                          // RASPMETAL: all that came (read_in takes one)
    s_ch_r = s_ch_w = 0;
}

// The cells to the frame; then, unless an operation runs, a wait for the next input (at most
// 100 ms: messages expire)

static void present(void)
{
    draw_toast();
    grid_flush();
    fmp_present();                                      // RASPMETAL: and the link's `fm` (fm_state())
    if (s_busy || !s_on) return;
    ui_input_t e;
    if (ui_input(&e, 100)) ui_unget(&e);
}

/* ---------- small helpers ---------- */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int cmp_ci(const char *a, const char *b)
{
    for (; *a && lower((uint8_t)*a) == lower((uint8_t)*b); a++, b++) {}
    return lower((uint8_t)*a) - lower((uint8_t)*b);
}

// shell pattern: * and ?, case-insensitive
static bool wild(const char *p, const char *s)
{
    for (; *p; p++, s++) {
        if (*p == '*') {
            while (p[1] == '*') p++;
            if (!p[1]) return true;
            for (; *s; s++)
                if (wild(p + 1, s)) return true;
            return false;
        }
        if (!*s || (*p != '?' && lower((uint8_t)*p) != lower((uint8_t)*s))) return false;
    }
    return !*s;
}

// A typed character (ASCII) -> code page 437 (the dialogs' lines); 0 if none. RASPMETAL: Unicode ->
// code page 850, the names' (ñ and the accents from the Spanish keyboard)
static uint8_t uni850(uint32_t u);
static uint8_t to437(int c) { return c >= 0x20 && c < 0x7F ? (uint8_t)c : c >= 0xA0 ? uni850((uint32_t)c) : 0; }

static void num(char *out, size_t len, uint64_t v)    // 1877232 -> "1,877,232"
{
    char t[32];
    int n = snprintf(t, sizeof(t), "%llu", (unsigned long long)v), o = 0;
    for (int i = 0; i < n && o < (int)len - 1; i++) {
        if (i && (n - i) % 3 == 0 && o < (int)len - 2) out[o++] = ',';
        out[o++] = t[i];
    }
    out[o] = 0;
}

static void size7(char *out, uint64_t v)              // a size in 7 characters; out: 24 bytes
{
    if (v < 10000000ULL) snprintf(out, 24, "%7llu", (unsigned long long)v);
    else if (v < 1000000ULL << 10) snprintf(out, 24, "%6lluK", (unsigned long long)(v >> 10));
    else snprintf(out, 24, "%6lluM", (unsigned long long)(v >> 20));
}

static void date8(char *out, uint16_t d)              // "26-10-31"; out: 24 bytes
{
    snprintf(out, 24, "%02u-%02u-%02u", (unsigned)((1980 + (d >> 9)) % 100), (unsigned)((d >> 5) & 15),
             (unsigned)(d & 31));
}

static const char *fr_text(FRESULT r)
{
    static const char *const t[] = {
        "ok", "disk error", "internal error", "card not ready", "no such file", "no such folder",
        "invalid name", "denied (read-only, or the card is full)", "it already exists", "invalid object",
        "write-protected", "invalid drive", "no card", "no FAT file system", "aborted", "timeout",
        "in use", "out of memory", "too many open files", "invalid parameter",
    };
    return (unsigned)r < sizeof(t) / sizeof(t[0]) ? t[r] : "error";
}

static void message(int col, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_msg, sizeof(s_msg), fmt, ap);
    va_end(ap);
    s_msg_col = col;
    s_msg_until = fmp_us() + 4000000;
}

// RASPMETAL: SD images open as folders. A panel's folder stays a card path, the image's file one of its
// folders ("/ZXNEXT/nextzxos.img/NEXTZXOS"); fpath() turns what lies inside an image into that image's volume
// ("SD2:/NEXTZXOS"). Up to one in each panel, in two slots, SD2: and FD:; an image closes when neither panel is
// in it.
static const char *in_image_at(const char *dir, int *slot)  // dir's folder inside an open image ("/", "/NEXTZXOS"),
{                                                            // or NULL; *slot: which
    for (int k = 0; k < FMP_IMAGES; k++) {
        const size_t l = strlen(s_img[k]);
        if (!l || strncasecmp(dir, s_img[k], l) || (dir[l] && dir[l] != '/')) continue;
        if (slot) *slot = k;
        return dir[l] ? dir + l : "/";
    }
    return NULL;
}

static const char *in_image(const char *dir)    { return in_image_at(dir, NULL); }

static int image_slot(const char *dir)          // the image dir is in, or -1 (the card)
{
    int k = -1;
    in_image_at(dir, &k);
    return k;
}

static bool image_name(const char *name)        // a disk image by its name: .img, .mmc (ZEsarUX's)
{
    const char *x = strrchr(name, '.');
    return x && (!strcasecmp(x, ".img") || !strcasecmp(x, ".mmc"));
}

// "<volume><dir>/<name>" (name NULL: the folder itself); RASPMETAL: "SD:/APPS/nick", "SD2:/NEXTZXOS" in an image
static bool fpath(char *out, size_t len, const char *dir, const char *name)
{
    int k = -1;
    const char *vol = FMP_VOLUME, *in = in_image_at(dir, &k);
    if (in) vol = s_ivol[k], dir = in;
    int n = name ? snprintf(out, len, "%s%s%s%s", vol, dir, strcmp(dir, "/") ? "/" : "", name)
                 : snprintf(out, len, "%s%s", vol, dir);
    return n < (int)len;
}

static int path_slot(const char *fp)            // the open image a FatFs path is in, or -1 (the card)
{
    for (int k = 0; k < FMP_IMAGES; k++)
        if (!strncmp(fp, s_ivol[k], strlen(s_ivol[k]))) return k;
    return -1;
}

static bool image_path(const char *fp)          // a FatFs path in an open image
{
    return path_slot(fp) >= 0;
}

// A FatFs path on the card that is an open image, or a folder holding it: not to be changed while it is open; its
// slot, or -1
static int holds_image(const char *fp)
{
    const size_t vl = strlen(FMP_VOLUME);
    if (strncmp(fp, FMP_VOLUME, vl)) return -1;
    const char *p = fp + vl;
    const size_t l = strlen(p);
    for (int k = 0; k < FMP_IMAGES; k++) {
        const char *img = s_img[k];
        if (img[0] && (!strcasecmp(p, img) || (l && !strncasecmp(img, p, l) && (img[l] == '/' || !strcmp(p, "/")))))
            return k;
    }
    return -1;
}

// a card path for the user: "SD:" + dir (RASPMETAL: the ESP32's "/sd" + dir)
static bool shown(char *out, size_t len, const char *dir)
{
    return snprintf(out, len, "%s%s", CARD_ROOT, dir) < (int)len;
}

static bool join(char *out, size_t len, const char *dir, const char *name)
{
    return snprintf(out, len, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", name) < (int)len;
}

static const char *base(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

// RASPMETAL: a file's protection (fm_platform.h, rmfiles' rule), by its FatFs path or a root name
static int prot_path(const char *fp)
{
    if (image_path(fp)) return 0;                       // an image's files are not the Pi's
    const char *p = strchr(fp, ':');
    return fmp_protection(p ? p + 1 : fp);
}

static int prot_root(const char *name)
{
    char t[300];
    snprintf(t, sizeof(t), "/%s", name);
    return fmp_protection(t);
}

/* ---------- panels ---------- */

static int s_sort_key;
static bool s_sort_rev;

static int cmp_ent(const void *a, const void *b)
{
    const ent_t *x = a, *y = b;
    if (strcmp(x->name, "..") == 0) return -1;
    if (strcmp(y->name, "..") == 0) return 1;
    bool dx = x->attr & AM_DIR, dy = y->attr & AM_DIR;
    if (dx != dy) return dx ? -1 : 1;                   // folders first
    int c = 0;
    switch (s_sort_key) {
    case SORT_EXT: {
        const char *ex = strrchr(x->name, '.'), *ey = strrchr(y->name, '.');
        c = cmp_ci(ex ? ex : "", ey ? ey : "");
        break;
    }
    case SORT_DATE: {
        uint32_t tx = (uint32_t)x->fdate << 16 | x->ftime, ty = (uint32_t)y->fdate << 16 | y->ftime;
        c = tx < ty ? -1 : tx > ty;
        break;
    }
    case SORT_SIZE: c = x->size < y->size ? -1 : x->size > y->size; break;
    }
    if (!c) c = cmp_ci(x->name, y->name);
    return s_sort_rev ? -c : c;
}

static void sort_panel(panel_t *p)
{
    s_sort_key = p->sort;
    s_sort_rev = p->rev;
    qsort(p->ent, p->n, sizeof(ent_t), cmp_ent);
}

static int find(const panel_t *p, const char *name)
{
    for (int i = 0; name && i < p->n; i++)
        if (strcmp(p->ent[i].name, name) == 0) return i;
    return -1;
}

static void refresh_space(void)
{
    s_total = s_free = 0;
    DWORD nfree;
    FATFS *fs;
    if (s_drive >= 0 && f_getfree(FMP_VOLUME, &nfree, &fs) == FR_OK) {     // RASPMETAL
        s_total = (uint64_t)(fs->n_fatent - 2) * fs->csize * FF_MAX_SS;
        s_free = (uint64_t)nfree * fs->csize * FF_MAX_SS;
    }
    for (int k = 0; k < FMP_IMAGES; k++) {              // RASPMETAL
        s_itotal[k] = s_ifree[k] = 0;
        if (s_img[k][0] && f_getfree(s_ivol[k], &nfree, &fs) == FR_OK) {
            s_itotal[k] = (uint64_t)(fs->n_fatent - 2) * fs->csize * FF_MAX_SS;
            s_ifree[k] = (uint64_t)nfree * fs->csize * FF_MAX_SS;
        }
    }
}

static void add_ent(panel_t *p, const char *name, const FILINFO *fi)
{
    size_t l = strlen(name) + 1;
    if (p->n >= s_ent_max || p->used + l > s_arena) {
        p->truncated = true;
        return;
    }
    ent_t *e = &p->ent[p->n++];
    e->name = memcpy(p->arena + p->used, name, l);
    p->used += l;
    e->size = fi ? (uint32_t)fi->fsize : 0;
    e->fdate = fi ? fi->fdate : 0;
    e->ftime = fi ? fi->ftime : 0;
    e->attr = fi ? fi->fattrib : AM_DIR;
    e->sel = false;
    e->dsize = -1;
}

// RASPMETAL: an open image closes when neither panel is in it any more
static void image_check(void)
{
    for (int k = 0; k < FMP_IMAGES; k++) {
        if (!s_img[k][0] || image_slot(s_p[0].dir) == k || image_slot(s_p[1].dir) == k) continue;
        FM_LOG("fm_image leave \"%s\" slot %d", s_img[k], k);
        fmp_image_close(k);
        s_img[k][0] = 0;
        s_itotal[k] = s_ifree[k] = 0;
    }
}

// Read the panel's folder; the cursor goes to `keep` if it is there. A folder that is gone sends
// the panel to the nearest one that is still there.
static void load(panel_t *p, const char *keep)
{
    char keepbuf[256];
    if (keep) strlcpy(keepbuf, keep, sizeof(keepbuf));
    p->n = 0;
    const int old_cur = p->cur, old_top = p->top;
    p->used = 0;
    p->nsel = 0;
    p->selbytes = 0;
    p->truncated = false;
    if (!p->ent || !p->arena) return;
    const int64_t t0 = fmp_us();
    FF_DIR *d = malloc(sizeof(FF_DIR));
    FILINFO *fi = malloc(sizeof(FILINFO));
    for (;;) {
        if (s_drive < 0 || !d || !fi) break;
        char path[PATHLEN + 8];
        fpath(path, sizeof(path), p->dir, NULL);
        if (f_opendir(d, path) == FR_OK) {
            if (strcmp(p->dir, "/")) add_ent(p, "..", NULL);
            while (f_readdir(d, fi) == FR_OK && fi->fname[0]) {
                if (!s_hidden && (fi->fname[0] == '.' || (fi->fattrib & (AM_HID | AM_SYS)))) continue;
                if (!strcmp(p->dir, "/") && prot_root(fi->fname) == 3) continue;   // RASPMETAL: the Wi-Fi keys
                add_ent(p, fi->fname, fi);
            }
            f_closedir(d);
            break;
        }
        if (!strcmp(p->dir, "/")) break;                // the card cannot be read
        char *s = strrchr(p->dir, '/');                 // the folder is gone: its parent
        if (s == p->dir) s[1] = 0;
        else *s = 0;
    }
    free(d);
    free(fi);
    image_check();                                      // RASPMETAL
    const int64_t t1 = fmp_us();
    sort_panel(p);
    FM_LOG("fm_load dir=\"%s\" entries=%d names=%u read_ms=%lld sort_ms=%lld%s", p->dir, p->n, (unsigned)p->used,
             (long long)((t1 - t0) / 1000), (long long)((fmp_us() - t1) / 1000), p->truncated ? " truncated" : "");
    // the cursor on `keep`; if that is gone (deleted, moved), where it was
    int i = keep ? find(p, keepbuf) : -1;
    p->cur = i >= 0 ? i : keep && old_cur < p->n ? old_cur : keep && p->n ? p->n - 1 : 0;
    p->top = keep ? old_top : 0;
}

static void reload_all(void)
{
    for (int i = 0; i < 2; i++) {
        panel_t *p = &s_p[i];
        load(p, p->n && p->cur < p->n ? p->ent[p->cur].name : NULL);
    }
    refresh_space();
}

static void card_check(void)
{
    s_drive = fmp_card_ready() ? 0 : -1;               // RASPMETAL: mounted at the start, by the platform
}

static void cd(panel_t *p, const char *name)
{
    char old[PATHLEN], keep[256] = "";
    strlcpy(old, p->dir, sizeof(old));
    if (strcmp(name, "..") == 0) {
        strlcpy(keep, base(p->dir), sizeof(keep));
        char *s = strrchr(p->dir, '/');
        if (s == p->dir) s[1] = 0;
        else if (s) *s = 0;
    } else {
        char d[PATHLEN];
        join(d, sizeof(d), p->dir, name);
        if (strlen(d) >= sizeof(p->dir) - 1) {
            message(K_LRED, "Path too long");
            return;
        }
        strlcpy(p->dir, d, sizeof(p->dir));
    }
    load(p, keep[0] ? keep : NULL);
    if (p->n == 0 && s_drive >= 0 && strcmp(p->dir, old)) message(K_LRED, "Cannot read that folder");
}

static void set_sel(panel_t *p, ent_t *e, bool on)
{
    if (strcmp(e->name, "..") == 0 || e->sel == on) return;
    e->sel = on;
    int64_t sz = e->attr & AM_DIR ? (e->dsize > 0 ? e->dsize : 0) : e->size;
    p->nsel += on ? 1 : -1;
    p->selbytes += on ? sz : -sz;
}

static int visible(const panel_t *p) { return p->brief ? 2 * LROWS : LROWS; }

static void clamp(panel_t *p)
{
    if (p->cur >= p->n) p->cur = p->n - 1;
    if (p->cur < 0) p->cur = 0;
    if (p->cur < p->top) p->top = p->cur;
    if (p->cur >= p->top + visible(p)) p->top = p->cur - visible(p) + 1;
    if (p->top < 0) p->top = 0;
}

/* ---------- drawing ---------- */

// s cut to n columns: a longer name keeps its start and ends in '~'
static void fit(char *out, const char *s, int n)
{
    int l = (int)strlen(s);
    if (n < 1) {
        out[0] = 0;
        return;
    }
    if (l <= n) {
        strcpy(out, s);
        return;
    }
    memcpy(out, s, n - 1);
    out[n - 1] = '~';
    out[n] = 0;
}

static void frame(int x0, const char *title, bool hi)
{
    putc_(x0, 0, 0xC9, K_LGREY, K_BLUE);
    fill_row(x0 + 1, 0, PW - 2, 0xCD, K_LGREY, K_BLUE);
    putc_(x0 + PW - 1, 0, 0xBB, K_LGREY, K_BLUE);
    for (int y = 1; y < R_BOT; y++) {
        putc_(x0, y, 0xBA, K_LGREY, K_BLUE);
        putc_(x0 + PW - 1, y, 0xBA, K_LGREY, K_BLUE);
    }
    putc_(x0, R_SEP, FMP_CH_TEE_RIGHT, K_LGREY, K_BLUE);       // RASPMETAL: 437's 0xC7, a letter in 850
    fill_row(x0 + 1, R_SEP, PW - 2, 0xC4, K_LGREY, K_BLUE);
    putc_(x0 + PW - 1, R_SEP, FMP_CH_TEE_LEFT, K_LGREY, K_BLUE);  // 437's 0xB6
    putc_(x0, R_BOT, 0xC8, K_LGREY, K_BLUE);
    fill_row(x0 + 1, R_BOT, PW - 2, 0xCD, K_LGREY, K_BLUE);
    putc_(x0 + PW - 1, R_BOT, 0xBC, K_LGREY, K_BLUE);
    char t[MAXCOLS + 1];
    fit(t, title, PW - 6);
    char buf[MAXCOLS + 4];
    snprintf(buf, sizeof(buf), " %s ", t);
    put(x0 + (PW - (int)strlen(buf)) / 2, 0, buf, (int)strlen(buf), hi ? K_BLACK : K_LGREY, hi ? K_CYAN : K_BLUE);
}

static int ent_fg(const ent_t *e)
{
    if (e->sel) return K_YELLOW;
    if (e->attr & AM_DIR) return K_WHITE;
    if (e->attr & (AM_HID | AM_SYS) || e->name[0] == '.') return K_DGREY;
    const char *x = strrchr(e->name, '.');
    if (x && cmp_ci(x, ".img") == 0) return K_LGREEN;   // app images, like mc's executables (RASPMETAL: kernels)
    return K_LGREY;
}

static void ent_cell(const panel_t *p, int i, bool cursor, int x, int y, int w, bool full)
{
    const ent_t *e = &p->ent[i];
    int fg = ent_fg(e), bg = K_BLUE;
    if (cursor) {
        bg = K_CYAN;
        fg = e->sel ? K_YELLOW : K_BLACK;
    }
    char nm[260], cut[MAXCOLS + 1];
    // in greys a selection shows by its mark: its yellow is barely brighter there
    snprintf(nm, sizeof(nm), "%s%s", e->sel && s_lay.mono ? "*" : e->attr & AM_DIR ? "/" : " ", e->name);
    fit(cut, nm, full ? NAME_W : w);
    put(x, y, cut, full ? NAME_W : w, fg, bg);
    if (!full) return;
    char sz[24], dt[24];
    if (strcmp(e->name, "..") == 0) strcpy(sz, "UP--DIR");
    else if (!(e->attr & AM_DIR)) size7(sz, e->size);
    else if (e->dsize >= 0) size7(sz, e->dsize);
    else strcpy(sz, "  <DIR>");
    int sfg = cursor ? K_BLACK : K_LGREY;               // the column lines inside the cursor bar
    putc_(x + NAME_W, y, 0xB3, sfg, bg);
    put(x + NAME_W + 1, y, sz, 7, fg, bg);
    if (!s_dates) return;
    if (e->fdate) date8(dt, e->fdate);
    else dt[0] = 0;
    putc_(x + NAME_W + 8, y, 0xB3, sfg, bg);
    put(x + NAME_W + 9, y, dt, 8, fg, bg);
}

static void draw_panel(int x0, panel_t *p, bool active)
{
    char title[PATHLEN + 8];
    shown(title, sizeof(title), p->dir);
    if ((int)strlen(title) > PW - 6) {                  // keep the end of a long path
        char t[PATHLEN + 8];
        snprintf(t, sizeof(t), "...%s", title + strlen(title) - (PW - 9));
        strlcpy(title, t, sizeof(title));
    }
    frame(x0, title, active);
    clamp(p);
    int x = x0 + 1;
    if (!p->brief) {
        put(x, 1, s_dates ? "   Name" : "  Name", NAME_W, K_YELLOW, K_BLUE);
        putc_(x + NAME_W, 1, 0xB3, K_LGREY, K_BLUE);
        put(x + NAME_W + 1, 1, "   Size", 7, K_YELLOW, K_BLUE);
        if (s_dates) {
            putc_(x + NAME_W + 8, 1, 0xB3, K_LGREY, K_BLUE);
            put(x + NAME_W + 9, 1, "  Date", 8, K_YELLOW, K_BLUE);
        }
        for (int r = 0; r < LROWS; r++) {
            int i = p->top + r;
            if (i < p->n) {
                ent_cell(p, i, active && i == p->cur, x, 2 + r, NAME_W, true);
            } else {
                put(x, 2 + r, "", NAME_W, K_LGREY, K_BLUE);
                putc_(x + NAME_W, 2 + r, 0xB3, K_LGREY, K_BLUE);
                put(x + NAME_W + 1, 2 + r, "", 7, K_LGREY, K_BLUE);
                if (s_dates) {
                    putc_(x + NAME_W + 8, 2 + r, 0xB3, K_LGREY, K_BLUE);
                    put(x + NAME_W + 9, 2 + r, "", 8, K_LGREY, K_BLUE);
                }
            }
        }
        putc_(x + NAME_W, R_SEP, 0xC1, K_LGREY, K_BLUE);
        if (s_dates) putc_(x + NAME_W + 8, R_SEP, 0xC1, K_LGREY, K_BLUE);
    } else {
        const int wl = (PW - 3) / 2, wr = PW - 3 - wl;
        put(x, 1, "  Name", wl, K_YELLOW, K_BLUE);
        putc_(x + wl, 1, 0xB3, K_LGREY, K_BLUE);
        put(x + wl + 1, 1, "  Name", wr, K_YELLOW, K_BLUE);
        for (int c = 0; c < 2; c++) {
            for (int r = 0; r < LROWS; r++) {
                int i = p->top + c * LROWS + r, cx = c ? x + wl + 1 : x, w = c ? wr : wl;
                if (i < p->n) ent_cell(p, i, active && i == p->cur, cx, 2 + r, w, false);
                else put(cx, 2 + r, "", w, K_LGREY, K_BLUE);
                if (!c) putc_(x + wl, 2 + r, 0xB3, K_LGREY, K_BLUE);
            }
        }
        putc_(x + wl, R_SEP, 0xC1, K_LGREY, K_BLUE);
    }
    // the selection on the separator, the cursor's name below it, the card's space at the bottom
    char buf[96], a[32];
    if (p->nsel) {
        num(a, sizeof(a), p->selbytes);
        snprintf(buf, sizeof(buf), " %s B, %d file%s ", a, p->nsel, p->nsel == 1 ? "" : "s");
        if ((int)strlen(buf) > PW - 2) snprintf(buf, sizeof(buf), " %d selected ", p->nsel);
        put(x0 + (PW - (int)strlen(buf)) / 2, R_SEP, buf, (int)strlen(buf), K_YELLOW, K_BLUE);
    }
    bool msg = active && s_msg[0] && fmp_us() < s_msg_until;
    if (active && s_qsn) {
        snprintf(buf, sizeof(buf), "Search: %s", s_qs);
        put(x, R_STAT, buf, PW - 2, K_BLACK, K_CYAN);
    } else if (msg) {
        put(x, R_STAT, s_msg, PW - 2, s_msg_col, K_BLUE);
    } else if (p->n) {
        const ent_t *e = &p->ent[p->cur];
        char nm[MAXCOLS + 1];
        const bool date = e->fdate && (int)strlen(e->name) + 10 <= PW - 2;
        fit(nm, e->name, date ? PW - 2 - 9 : PW - 2);
        put(x, R_STAT, nm, PW - 2, K_LGREY, K_BLUE);
        if (date) {
            snprintf(buf, sizeof(buf), "%04u-%02u-%02u", 1980 + (e->fdate >> 9), (e->fdate >> 5) & 15, e->fdate & 31);
            put(x0 + PW - 1 - 10, R_STAT, buf, 10, K_LGREY, K_BLUE);
        }
    } else {
        put(x, R_STAT, s_drive < 0 ? "No card" : p->truncated ? "" : "(empty)", PW - 2, K_LRED, K_BLUE);
    }
    const int ik = image_slot(p->dir);                  // RASPMETAL: the image's space in it
    const uint64_t total = ik >= 0 ? s_itotal[ik] : s_total, avail = ik >= 0 ? s_ifree[ik] : s_free;
    if (total) {
        snprintf(buf, sizeof(buf), " %lluM/%lluM ", (unsigned long long)(avail >> 20),
                 (unsigned long long)(total >> 20));
        put(x0 + PW - 2 - (int)strlen(buf), R_BOT, buf, (int)strlen(buf), K_LGREY, K_BLUE);
    }
    if (p->truncated) put(x0 + 2, R_BOT, " (more) ", 8, K_LRED, K_BLUE);
}

// The other panel's view of the active panel's file
static struct {
    char key[PATHLEN + 260];
    bool app;
    app_info_t desc;                                    // RASPMETAL: an app folder's info.txt
} s_inf;

static void draw_info(int x0, panel_t *p)
{
    frame(x0, "Info", false);
    for (int y = 1; y < R_SEP; y++) put(x0 + 1, y, "", PW - 2, K_LGREY, K_BLUE);
    put(x0 + 1, R_STAT, "", PW - 2, K_LGREY, K_BLUE);
    const int lw = 6;                                   // the labels' column
    int x = x0 + 2, y = 2, vw = PW - 4 - lw;
    char buf[300], v[MAXCOLS + 1];
    if (!p->n) return;
    const ent_t *e = &p->ent[p->cur];
    char key[sizeof(s_inf.key)];
    snprintf(key, sizeof(key), "%s/%s", p->dir, e->name);
    if (strcmp(key, s_inf.key)) {                       // read an app's description once
        strlcpy(s_inf.key, key, sizeof(s_inf.key));
        s_inf.app = false;
        // RASPMETAL: an app's folder, or its kernel: the folder's info.txt
        char fp[PATHLEN + 280];
        if ((e->attr & AM_DIR) && strcmp(e->name, "..")) {
            fpath(fp, sizeof(fp), p->dir, e->name);
            s_inf.app = read_app_info(fp, &s_inf.desc);
        } else if (!(e->attr & AM_DIR) && !cmp_ci(e->name, "kernel8.img") && strcmp(p->dir, "/")) {
            fpath(fp, sizeof(fp), p->dir, NULL);
            s_inf.app = read_app_info(fp, &s_inf.desc);
        }
    }
#define LINE(label, ...) do { snprintf(buf, sizeof(buf), __VA_ARGS__); fit(v, buf, vw); \
        put(x, y, label, lw, K_YELLOW, K_BLUE); put(x + lw, y, v, vw, K_WHITE, K_BLUE); y++; } while (0)
    LINE("File", "%s", e->name);
    shown(buf, sizeof(buf), p->dir);
    char loc[300];
    strlcpy(loc, buf, sizeof(loc));
    LINE("In", "%s", loc);
    if (strcmp(e->name, "..") == 0) {
        LINE("", "the folder above");
    } else if (e->attr & AM_DIR) {
        if (e->dsize >= 0) {
            num(v, sizeof(v), e->dsize);
            char n2[40];
            strlcpy(n2, v, sizeof(n2));
            LINE("Size", "%s B", n2);
        } else {
            LINE("Size", "Ctrl-Space to count");       // RASPMETAL: "KEY to do"
        }
    } else {
        num(v, sizeof(v), e->size);
        char n2[40];
        strlcpy(n2, v, sizeof(n2));
        LINE("Size", "%s B", n2);
        if (image_name(e->name)) LINE("", "a disk image: Enter to open");     // RASPMETAL ("KEY to do")
    }
    if (e->fdate)
        LINE("Date", "%04u-%02u-%02u %02u:%02u", 1980 + (e->fdate >> 9), (e->fdate >> 5) & 15, e->fdate & 31,
             e->ftime >> 11, (e->ftime >> 5) & 63);
    if (strcmp(e->name, "..")) {
        LINE("Attr", "%s%s%s%s%s", e->attr & AM_RDO ? "R " : "", e->attr & AM_HID ? "H " : "",
             e->attr & AM_SYS ? "S " : "", e->attr & AM_ARC ? "A" : "",
             e->attr & (AM_RDO | AM_HID | AM_SYS | AM_ARC) ? "" : "-");
    }
    if (s_inf.app) {
        y++;
        LINE("App", "%s", s_inf.desc.title);
        if (s_inf.desc.kind[0]) LINE("Kind", "%s", s_inf.desc.kind);
    }
    y = R_SEP - 3;
    const int ik = image_slot(p->dir);                  // RASPMETAL
    if (ik >= 0 && s_itotal[ik] && y > 2) {
        LINE("Image", "%s, %llu MB", base(s_img[ik]), (unsigned long long)(s_itotal[ik] >> 20));
        LINE("Free", "%llu MB (%d %%)", (unsigned long long)(s_ifree[ik] >> 20), (int)(s_ifree[ik] * 100 / s_itotal[ik]));
    } else if (s_total && y > 2) {
        LINE("Card", "%s, %llu MB", fmp_card_name(), (unsigned long long)(s_total >> 20));
        LINE("Free", "%llu MB (%d %%)", (unsigned long long)(s_free >> 20), (int)(s_free * 100 / s_total));
    }
#undef LINE
}

// The function keys across the key bar's row, as mc lays them out: the first set of labels (full,
// four letters, three) that fits, the cells left over shared out between the keys. An empty label
// keeps one cell, so the numbers stay apart. Twelve keys in 72 columns (11 Mode, 12 Vid: F11, F12),
// ten in 48, where they do not fit.
static void draw_keybar(const char *const *k, const char *const *k4, const char *const *k3)
{
    const char *const *sets[3] = {k, k4, k3}, *const *l = k3;
    const int x0 = row_lo(R_KEYS), w = row_hi(R_KEYS) - x0, nk = COLS >= 72 ? 12 : 10;
    int len[12], used = 0;
    for (int set = 0; set < 3; set++) {
        l = sets[set];
        used = 0;
        for (int i = 0; i < nk; i++) {
            len[i] = (int)strlen(l[i]);
            len[i] = len[i] < 1 ? 1 : len[i];
            used += (i >= 9 ? 2 : 1) + len[i];
        }
        if (used <= w) break;
    }
    while (used > w) {                                  // a frame too narrow even for three: the longest cut
        int m = 0;
        for (int i = 1; i < nk; i++) m = len[i] > len[m] ? i : m;
        if (len[m] <= 1) break;
        len[m]--;
        used--;
    }
    const int spare = w - used > 0 ? w - used : 0;
    s_kbn = nk;                                         // RASPMETAL: where the keys are, for the mouse
    s_kbx[nk] = x0 + w;
    for (int i = 0, x = x0; i < nk; i++) {
        s_kbx[i] = x;
        char n[4];
        const int nl = snprintf(n, sizeof(n), "%d", i + 1);
        const int lw = len[i] + spare / nk + (i < spare % nk);
        char t[MAXCOLS + 1];
        snprintf(t, sizeof(t), "%.*s", len[i], l[i]);
        put(x, R_KEYS, n, nl, K_LGREY, K_BLACK);
        put(x + nl, R_KEYS, t, lw, K_BLACK, K_CYAN);
        x += nl + lw;
    }
}

static const char *const k_keys_panels[12] = {"Help", "Info", "View", "Edit", "Copy", "Move", "Mkdir", "Del",
                                              "Menu", "Quit", "Mode", "Vid"};
static const char *const k_keys_four[12] = {"Help", "Info", "View", "Edit", "Copy", "Move", "MkDr", "Del",
                                            "Menu", "Quit", "Mode", "Vid"};
static const char *const k_keys_short[12] = {"Hlp", "Inf", "Vw", "Ed", "Cpy", "Mov", "Mkd", "Del", "Mnu", "Qt",
                                             "Mod", "Vid"};

static void draw_quick(int x0, panel_t *p);
static void view_file(panel_t *p, const ent_t *e);
static void open_file(panel_t *p, const ent_t *e);
static void edit_file(const char *dir, const char *name);
static void new_file(void);

static void tree_panel(int x0, int i, bool active);    // RASPMETAL: R7
static void tree_keybar(void);

static void draw_all(void)
{
    for (int y = 0; y < ROWS; y++) row_margin(y, 0xFF);
    for (int i = 0; i < 2; i++) {
        if (s_tree[i]) tree_panel(i * PW, i, i == s_act);
        else if (s_info && i != s_act) draw_info(i * PW, &s_p[s_act]);
        else if (s_qview && i != s_act) draw_quick(i * PW, &s_p[s_act]);
        else draw_panel(i * PW, &s_p[i], i == s_act);
    }
    for (int y = 0; y < R_KEYS; y++) put(2 * PW, y, "", COLS - 2 * PW, K_LGREY, K_BLUE);   // an odd column
    if (s_tree[s_act]) tree_keybar();
    else draw_keybar(k_keys_panels, k_keys_four, k_keys_short);
}

// what modal boxes (dialogs, menus, progress) are drawn over: the panels, or the viewer
static void (*s_bg)(void) = draw_all;

/* ---------- dialogs ---------- */

typedef struct {
    const char *title;
    const char *lines[8];
    int nlines;
    const char *const *buttons;
    int nbuttons, sel;
    char *input;                        // an editable line (code page 437), or NULL
    size_t input_len;
    bool error;
    const char *rows[4];                // RASPMETAL: mc's rows of buttons, each after its label ("": none);
    int row_n[4];                       // the buttons in each row, in order; nrows 0: one row, centred
    int nrows;
} dlg_t;

static int dlg_w(void) { return COLS - 2 < 64 ? COLS - 2 : 64; }

static void draw_box(int x, int y, int w, int h, const char *title, int fg, int bg)
{
    for (int r = 0; r < h; r++) put(x, y + r, "", w, fg, bg);
    putc_(x + 1, y, 0xDA, fg, bg);
    fill_row(x + 2, y, w - 4, 0xC4, fg, bg);
    putc_(x + w - 2, y, 0xBF, fg, bg);
    for (int r = 1; r < h - 1; r++) {
        putc_(x + 1, y + r, 0xB3, fg, bg);
        putc_(x + w - 2, y + r, 0xB3, fg, bg);
    }
    putc_(x + 1, y + h - 1, 0xC0, fg, bg);
    fill_row(x + 2, y + h - 1, w - 4, 0xC4, fg, bg);
    putc_(x + w - 2, y + h - 1, 0xD9, fg, bg);
    if (!title[0]) return;                              // RASPMETAL: no title, no gap in the border
    char t[MAXCOLS + 1], u[MAXCOLS + 4];
    fit(t, title, w - 6);
    snprintf(u, sizeof(u), " %s ", t);
    put(x + (w - (int)strlen(u)) / 2, y, u, (int)strlen(u), bg == K_RED ? K_YELLOW : K_BLUE, bg);
}

// RASPMETAL: a button's key, mc's: '&' before a letter of its label ("A&ll") draws the letter in the hot colour,
// and the letter presses the button where letters type nothing (a dialog without a line of text, the progress
// box). A label without one: its first letter, unmarked. Red, the menus' too

static int lab_len(const char *s)
{
    int n = 0;
    for (; *s; s++)
        if (*s != '&' || !s[1]) n++;
    return n;
}

static int lab_key(const char *s)
{
    const char *a = strchr(s, '&');
    return lower((uint8_t)(a && a[1] ? a[1] : s[0]));
}

static int hot_fg(int bg)
{
    return bg == K_RED ? K_YELLOW : K_RED;              // on an error's box yellow, as mc's
}

// "[ label ]", or "[label]" when tight, at x, its key marked when hot; its width
static int put_button(int x, int y, const char *s, bool tight, bool hot, int fg, int bg)
{
    int cx = x;
    putc_(cx++, y, '[', fg, bg);
    if (!tight) putc_(cx++, y, ' ', fg, bg);
    for (; *s; s++) {
        if (*s == '&' && s[1]) {
            s++;
            putc_(cx++, y, (uint8_t)*s, hot ? hot_fg(bg) : fg, bg);
        } else {
            putc_(cx++, y, (uint8_t)*s, fg, bg);
        }
    }
    if (!tight) putc_(cx++, y, ' ', fg, bg);
    putc_(cx++, y, ']', fg, bg);
    return cx - x;
}

static int s_dlg_bx[8], s_dlg_bw[8], s_dlg_by[8];    // RASPMETAL: the buttons, as last drawn (R9)

// RASPMETAL: where a dialog's buttons go, from its first line of buttons y0: each row after its label, the
// labels' column as wide as the widest (mc's "Overwrite this file?"); without labels, one row centred.
// "[ Yes ]", or "[Yes]" everywhere when a row would not fit; a label above its row when even that does not fit
typedef struct {
    int bx[8], by[8], bw[8];
    int lx[4], ly[4];                   // ly -1: nothing to draw
    int lines;
    bool tight;
} dlg_lay_t;

static void dlg_layout(const dlg_t *d, int x, int w, int y0, dlg_lay_t *L)
{
    const int iw = w - 6, x0 = x + 3, nrows = d->nrows > 0 ? d->nrows : 1;
    int count[4], lw = 0;
    for (int r = 0; r < nrows; r++) {
        count[r] = d->nrows > 0 ? d->row_n[r] : d->nbuttons;
        int l = d->nrows > 0 ? (int)strlen(d->rows[r]) : 0;
        if (l && l + 1 > lw) lw = l + 1;
    }
    for (L->tight = false;; L->tight = true) {
        bool fits = true;
        for (int r = 0, i = 0; r < nrows; i += count[r++]) {
            int rw = lw;
            for (int k = 0; k < count[r]; k++) rw += lab_len(d->buttons[i + k]) + (L->tight ? 2 : 4) + (k ? 1 : 0);
            if (rw > iw) fits = false;
        }
        if (fits || L->tight) break;
    }
    bool above = false;                                 // a row too wide beside its label: every label above
    for (int r = 0, i = 0; lw && r < nrows; i += count[r++]) {
        int rw = lw;
        for (int k = 0; k < count[r]; k++) rw += lab_len(d->buttons[i + k]) + (L->tight ? 2 : 4) + (k ? 1 : 0);
        if (rw > iw) above = true;
    }
    int y = y0;
    for (int r = 0, i = 0; r < nrows; i += count[r++]) {
        int rw = 0;
        for (int k = 0; k < count[r]; k++) rw += lab_len(d->buttons[i + k]) + (L->tight ? 2 : 4) + (k ? 1 : 0);
        const bool label = d->nrows > 0 && d->rows[r][0];
        int bx, left;
        L->lx[r] = x0;
        L->ly[r] = -1;
        if (!lw) left = bx = x + (w - rw) / 2;
        else if (!above) left = bx = x0 + lw, L->ly[r] = label ? y : -1;
        else left = bx = x0, L->ly[r] = label ? y++ : -1;
        for (int k = 0; k < count[r]; k++) {
            const int bw = lab_len(d->buttons[i + k]) + (L->tight ? 2 : 4);
            if (k && bx + bw > x + w - 3) bx = left, y++;   // past the box: on to the next line
            if (i + k < 8) L->bx[i + k] = bx, L->by[i + k] = y, L->bw[i + k] = bw;
            bx += bw + 1;
        }
        y++;
    }
    L->lines = y - y0;
}

// RASPMETAL: a dialog with rows of buttons is as wide as they need, roomy, where the screen has the columns
static int dlg_width(const dlg_t *d)
{
    int w = dlg_w(), lw = 0, need = 0;
    for (int r = 0, i = 0; r < d->nrows; i += d->row_n[r++]) {
        int l = (int)strlen(d->rows[r]), rw = 0;
        if (l && l + 1 > lw) lw = l + 1;
        for (int k = 0; k < d->row_n[r]; k++) rw += lab_len(d->buttons[i + k]) + 4 + (k ? 1 : 0);
        if (rw > need) need = rw;
    }
    need += lw + 6;
    if (need > w) w = need < COLS - 2 ? need : COLS - 2;
    return w;
}

static void draw_dialog(const dlg_t *d, int cursor, int scroll, bool fresh)
{
    int w = dlg_width(d), x = (COLS - w) / 2;
    dlg_lay_t L;
    dlg_layout(d, x, w, 0, &L);
    int h = d->nlines + 3 + L.lines + (d->input ? 2 : 0), y = (ROWS - h) / 2;
    int fg = d->error ? K_WHITE : K_BLACK, bg = d->error ? K_RED : K_LGREY;
    draw_box(x, y, w, h, d->title, fg, bg);
    char t[MAXCOLS + 1];
    for (int i = 0; i < d->nlines; i++) {
        fit(t, d->lines[i] ? d->lines[i] : "", w - 6);
        put(x + 3, y + 1 + i, t, w - 6, fg, bg);
    }
    int r = y + 1 + d->nlines;
    if (d->input) {
        int fw = w - 6;
        put(x + 3, r + 1, d->input + scroll, fw, K_BLACK, K_CYAN);
        if (fresh) put(x + 3, r + 1, d->input + scroll, (int)strlen(d->input + scroll), K_WHITE, K_BLUE);
        int cx = cursor - scroll;
        if (cx >= 0 && cx < fw) {
            uint8_t ch = d->input[cursor] ? (uint8_t)d->input[cursor] : ' ';
            putc_(x + 3 + cx, r + 1, ch, K_CYAN, K_BLACK);      // the text cursor
        }
        r += 2;
    }
    // the buttons (RASPMETAL: in rows, their keys marked where letters press them)
    dlg_layout(d, x, w, r + 1, &L);
    for (int k = 0; k < (d->nrows > 0 ? d->nrows : 0); k++)
        if (L.ly[k] >= 0) put(L.lx[k], L.ly[k], d->rows[k], (int)strlen(d->rows[k]), fg, bg);
    for (int i = 0; i < d->nbuttons && i < 8; i++) {
        bool s = i == d->sel;
        put_button(L.bx[i], L.by[i], d->buttons[i], L.tight, !d->input, s ? K_BLACK : fg, s ? K_CYAN : bg);
        s_dlg_bx[i] = L.bx[i], s_dlg_by[i] = L.by[i], s_dlg_bw[i] = L.bw[i];   // RASPMETAL: for the mouse
    }
}

// Runs until a button is chosen (its index) or the dialog is cancelled (-1). A line given filled in
// shows selected: the first typed character replaces it; cursor keys or Backspace keep it to edit.
static int dialog(dlg_t *d)
{
    flush_input();
    int cur = d->input ? (int)strlen(d->input) : 0, scroll = 0, fw = dlg_w() - 6;
    bool fresh = d->input && d->input[0];
    for (;;) {
        if (!s_on) return -1;
        if (cur < scroll) scroll = cur;
        if (cur > scroll + fw - 1) scroll = cur - fw + 1;
        s_bg();
        draw_dialog(d, cur, scroll, fresh);
        present();
        in_t in;
        read_in(&in);
        // keyboard left / right: in the line if there is one, else between buttons; the pad's: buttons
        bool kl = kp(&in, KEY_LEFT), kr = kp(&in, KEY_RIGHT);
        if (kl || kr || kp(&in, KEY_HOME) || kp(&in, KEY_END)) fresh = false;
        if (kl && d->input && cur > 0) cur--;
        if (kr && d->input && d->input[cur]) cur++;
        if (((kl && !d->input) || (in.btn & B_LEFT)) && d->sel > 0) d->sel--;
        if (((kr && !d->input) || (in.btn & B_RIGHT)) && d->sel < d->nbuttons - 1) d->sel++;
        if (d->input && kp(&in, KEY_HOME)) cur = 0;
        if (d->input && kp(&in, KEY_END)) cur = (int)strlen(d->input);
        if (in.btn & B_A) return d->sel;
        if (in.btn & B_B) return -1;
        for (int i = 0; in.mouse && (in.mclick & 1) && i < d->nbuttons && i < 8; i++)     // RASPMETAL: a click
            if (in.my == s_dlg_by[i] && in.mx >= s_dlg_bx[i] && in.mx < s_dlg_bx[i] + s_dlg_bw[i]) return i;
        int c;
        while ((c = getch()) >= 0) {
            if (c == '\r') return d->sel;
            if (c == 27) return -1;
            if (c == '\t') {
                d->sel = (d->sel + 1) % d->nbuttons;
            } else if (d->input) {
                if (fresh && to437(c)) d->input[0] = 0, cur = 0;   // typing replaces the text given
                fresh = false;
                size_t l = strlen(d->input);
                if (c == 8 && cur > 0) {
                    memmove(d->input + cur - 1, d->input + cur, l - cur + 1);
                    cur--;
                } else if (c == 127 && cur < (int)l) {
                    memmove(d->input + cur, d->input + cur + 1, l - cur);
                } else if (to437(c) && l + 1 < d->input_len) {
                    memmove(d->input + cur + 1, d->input + cur, l - cur + 1);
                    d->input[cur++] = (char)to437(c);
                }
            } else {
                for (int i = 0; i < d->nbuttons; i++)      // a button's key (RASPMETAL: its '&' letter)
                    if (lower(c) == lab_key(d->buttons[i])) return i;
            }
        }
    }
}

static const char *const k_ok_cancel[] = {"&OK", "&Cancel"};
static const char *const k_yes_no[] = {"&Yes", "&No"};
static const char *const k_ok[] = {"&OK"};

static void alert(const char *title, const char *line1, const char *line2)
{
    dlg_t d = {.title = title, .lines = {line1, line2}, .nlines = line2 ? 2 : 1, .buttons = k_ok, .nbuttons = 1,
               .error = true};
    dialog(&d);
}

// A list to choose from (F9 / pad Y); the index chosen or -1
static int popup(const char *title, const char *const *items, int n, int sel)
{
    flush_input();
    int vis = n < ROWS - 2 ? n : ROWS - 2, top = 0;    // more items than rows: it scrolls
    int w = COLS - 2 < 34 ? COLS - 2 : 34, h = vis + 2, x = (COLS - w) / 2, y = (ROWS - h) / 2;
    for (;;) {
        if (!s_on) return -1;
        if (sel < top) top = sel;
        if (sel >= top + vis) top = sel - vis + 1;
        s_bg();
        draw_box(x, y, w, h, title, K_BLACK, K_LGREY);
        for (int r = 0; r < vis; r++) {
            int i = top + r;
            bool s = i == sel;
            put(x + 2, y + 1 + r, "", w - 4, K_BLACK, s ? K_CYAN : K_LGREY);
            const char *tab = strchr(items[i], '\t');        // "label\tkey": the key to the right
            put(x + 3, y + 1 + r, items[i], tab ? (int)(tab - items[i]) : w - 6, K_BLACK, s ? K_CYAN : K_LGREY);
            if (tab) put(x + w - 3 - (int)strlen(tab + 1), y + 1 + r, tab + 1, (int)strlen(tab + 1), K_BLACK, s ? K_CYAN : K_LGREY);
        }
        if (top > 0) putc_(x + w - 3, y + 1, 0x18, K_BLUE, K_LGREY);                   // more above
        if (top + vis < n) putc_(x + w - 3, y + vis, 0x19, K_BLUE, K_LGREY);           // more below
        present();
        in_t in;
        read_in(&in);
        if (rep(&in, KEY_UP, B_UP)) sel = (sel + n - 1) % n;
        if (rep(&in, KEY_DOWN, B_DOWN)) sel = (sel + 1) % n;
        if (in.btn & B_A) return sel;
        if (in.btn & (B_B | B_Y | B_HOME)) return -1;
        if (in.mouse && (in.mclick & 1))                // RASPMETAL: a click, on an item or away
            return in.mx >= x && in.mx < x + w && in.my > y && in.my <= y + vis ? top + in.my - y - 1 : -1;
        int c;
        while ((c = getch()) >= 0) {
            if (c == '\r') return sel;
            if (c == 27) return -1;
        }
        if (kp(&in, KEY_F(9)) || kp(&in, KEY_F(10))) return -1;
    }
}

// F12 (RASPMETAL): this output's video modes, the one showing chosen; Enter switches to another. It
// may boot File Commander again in it; rmvideo then asks "Enter to keep it" for 10 s, and goes back
// without an answer. Not inside itself (F12 within its own list).
static void video_menu(void)
{
    static bool open;
    if (open) return;
    const char *names[16];
    int cur = 0;
    const int n = fmp_video_modes(names, 16, &cur);
    if (n <= 0) return;
    char items[16][40];
    const char *list[16];
    for (int i = 0; i < n; i++) {
        snprintf(items[i], sizeof(items[i]), "%s%s", names[i], i == cur ? "\tnow" : "");
        list[i] = items[i];
    }
    open = true;
    const int c = popup("Video mode", list, n, cur);
    open = false;
    if (c < 0 || c == cur) return;
    FM_LOG("fm_video %s -> %s", fmp_video_name(), names[c]);
    fmp_video_choose(c);
}

// A box of text over the current background, until any key (RASPMETAL: at most 60 cells wide)
static void show_text(const char *title, const char *const *t, int n)
{
    flush_input();
    int w = COLS - 2 < 60 ? COLS - 2 : 60, h = n + 2, x = (COLS - w) / 2, y = (ROWS - h) / 2;
    for (;;) {
        if (!s_on) return;
        s_bg();
        draw_box(x, y, w, h, title, K_BLACK, K_LGREY);
        for (int i = 0; i < n; i++) put(x + 3, y + 1 + i, t[i], w - 6, K_BLACK, K_LGREY);
        present();
        in_t in;
        read_in(&in);
        if (in.btn || in.nkeys || in.mclick || getch() >= 0) return;
    }
}

static void help(void)
{
    static const char *const t[] = {
        "Tab, pad left/right  the other panel",
        "Enter, A  open      Bksp, B  folder up",
        "Ins, Ctrl-T, X, Shift-arrows  select",
        "Keypad + - *  select by pattern, invert",
        "F2 info  F3 view  F4 edit  F5 copy",
        "F6 move  F7 new folder  F8 delete",
        "F9, pad Y  the menu bar   F10  leave",
        "Ctrl-Space  folder sizes  Ctrl-Q  quick",
        "Ctrl-F3..F6  sort  Alt-T  full / brief",
        "Alt-.  hidden  Alt-O/I  other panel here",
        "Left/Right menu, Tree: the tree (F4 static)",
        "Ctrl-U  swap       Ctrl-R  read again",
        "F11  the text size (composite: 72 / 48",
        "     columns, colour / grey)",
        "F12  the video mode",
        "Typing jumps to a name.",
    };
    show_text("Keys", t, sizeof(t) / sizeof(t[0]));
}

/* ---------- operations ---------- */

enum { REP_ASK, REP_ALL, REP_NONE, REP_NEWER, REP_SIZE };      // RASPMETAL: REP_SIZE, mc's "Size differs"

typedef struct {
    const char *verb;                   // "Copy", "Move", "Delete", "Counting"
    uint64_t total, done;
    uint64_t copied;                    // bytes really copied (the rate): done also counts skipped ones
    uint32_t files, done_files;
    uint32_t fsize, fdone;
    int64_t t0, next_draw;
    int64_t rd_us, wr_us, draw_us;      // where a copy's time goes (the log's fm_op)
    int64_t next_log, last_call, gap_us; // RASPMETAL: the progress in the log, the longest gap between calls
    bool abort, skip_all;
    bool skip;                          // the file being copied: given up, the copy goes on
    int focus;                          // the button with the focus: Skip, Abort
    int replace;
    uint8_t *buf;
} op_t;

// The paths an operation shows, "/sd/..."
static char s_op_src[PATHLEN + 8], s_op_dst[PATHLEN + 8];

static void op_path(char *out, const char *fp)              // FatFs's "0:/DOOM/x" -> "/sd/DOOM/x"
{
    const char *p = strchr(fp, ':');
    const int k = path_slot(fp);                        // RASPMETAL: "SD2:/X" -> "SD:/ZXNEXT/x.img/X"
    if (k >= 0 && s_img[k][0]) {
        snprintf(out, PATHLEN + 8, "%s%s%s", CARD_ROOT, s_img[k], strcmp(p + 1, "/") ? p + 1 : "");
        return;
    }
    snprintf(out, PATHLEN + 8, "%s%s", CARD_ROOT, p ? p + 1 : fp);
}

static void fit_end(char *out, const char *s, int n)       // a long path keeps its end: ".../name"
{
    const int l = (int)strlen(s);
    if (l <= n || n < 8) {
        fit(out, s, n);
        return;
    }
    snprintf(out, n + 1, "...%s", s + l - (n - 3));
}

// A bar as mc's: "[####      ]  85%" over w cells, the done part a solid block
static void op_bar(int x, int y, int w, uint64_t d, uint64_t n)
{
    const int bw = w - 7;
    d = d > n ? n : d;
    const int fill = n ? (int)(d * bw / n) : 0;
    char pct[8];
    snprintf(pct, sizeof(pct), " %3d%%", n ? (int)(d * 100 / n) : 0);
    putc_(x, y, '[', K_BLACK, K_LGREY);
    for (int i = 0; i < bw; i++) putc_(x + 1 + i, y, ' ', K_BLACK, i < fill ? K_BLUE : K_LGREY);
    putc_(x + 1 + bw, y, ']', K_BLACK, K_LGREY);
    put(x + 2 + bw, y, pct, 5, K_BLACK, K_LGREY);
}

static void hms(char *out, size_t n, int64_t secs)        // "0:01:05"
{
    snprintf(out, n, "%d:%02d:%02d", (int)(secs / 3600), (int)(secs / 60 % 60), (int)(secs % 60));
}

// The progress box, as mc's: what is worked on, a bar with its percentage,
// the time left; with more than one file the total too; then [ Skip ] [ Abort ] for a copy, [ Abort ]
// else. Left / Right, Tab, the d-pad: the focus; Enter or A: that button; S skip; Esc, A(bort), B
// abort. A folder's size shows the folder scanned and the count so far.
static void op_draw(op_t *o, bool force)
{
    const int64_t now = fmp_us();
    // RASPMETAL: every 10 s, the operation's progress in the log, so a reset mid-copy leaves it behind;
    // gap_ms is the longest time between two calls here, when nothing else is pumped
    if (o->last_call && now - o->last_call > o->gap_us) o->gap_us = now - o->last_call;
    o->last_call = now;
    if (now >= o->next_log) {
        if (o->next_log)
            FM_LOG("fm_op progress op=%s files=%lu bytes=%llu ms=%lld read_ms=%lld write_ms=%lld draw_ms=%lld "
                   "gap_ms=%lld at \"%s\"", o->verb, (unsigned long)o->done_files, (unsigned long long)o->done,
                   (long long)((now - o->t0) / 1000), (long long)(o->rd_us / 1000), (long long)(o->wr_us / 1000),
                   (long long)(o->draw_us / 1000), (long long)(o->gap_us / 1000), s_op_src);
        o->next_log = now + 10000000;
        o->gap_us = 0;
    }
    if (!force && now < o->next_draw) return;
    o->next_draw = now + 150000;
    const bool counting = !strcmp(o->verb, "Counting"), copying = !strcmp(o->verb, "Copy"),
               deleting = !strcmp(o->verb, "Delete");
    const int nb = copying ? 2 : 1;
    if (o->focus >= nb) o->focus = nb - 1;
    in_t in;
    read_in(&in);
    bool press = (in.btn & B_A) != 0;
    if (kp(&in, KEY_LEFT) || (in.btn & B_LEFT)) o->focus = 0;
    if (kp(&in, KEY_RIGHT) || (in.btn & B_RIGHT)) o->focus = nb - 1;
    int c;
    while ((c = getch()) >= 0) {
        if (c == 27 || lower(c) == 'a') o->abort = true;
        else if (c == '\t') o->focus = (o->focus + 1) % nb;
        else if (c == '\r') press = true;
        else if (lower(c) == 's' && copying) o->skip = true;
    }
    if (press) {
        if (nb == 2 && o->focus == 0) o->skip = true;
        else o->abort = true;
    }
    if ((in.btn & B_B) || !s_on) o->abort = true;

    s_bg();
    const int w = dlg_w(), iw = w - 6;
    const bool multi = o->files > 1;
    const int lines = counting ? 3 : deleting ? 4 : multi ? 8 : 6;
    const int h = lines + 4, x = (COLS - w) / 2, y = (ROWS - h) / 2;
    draw_box(x, y, w, h, counting ? "Folder size" : o->verb, K_BLACK, K_LGREY);
    char t[MAXCOLS + 1], u[MAXCOLS + 64], a[32], b[32];
    int r = y + 1;
#define TEXT(...) do { snprintf(u, sizeof(u), __VA_ARGS__); fit(t, u, iw); put(x + 3, r++, t, iw, K_BLACK, K_LGREY); } while (0)
#define PATH(p_) do { fit_end(t, p_, iw); put(x + 3, r++, t, iw, K_BLACK, K_LGREY); } while (0)
    if (counting) {
        TEXT("Scanning");
        PATH(s_op_src);
        num(a, sizeof(a), o->files);
        num(b, sizeof(b), o->total);
        TEXT("Files %s   Size %s B", a, b);
    } else if (deleting) {
        TEXT("Deleting");
        PATH(s_op_src);
        TEXT("Files %lu of %lu", (unsigned long)o->done_files, (unsigned long)o->files);
        op_bar(x + 3, r++, iw, o->total ? o->done : o->done_files, o->total ? o->total : o->files);
    } else {                                            // Copy, Move
        TEXT("Source");
        PATH(s_op_src);
        TEXT("Target");
        PATH(s_op_dst);
        if (copying) op_bar(x + 3, r++, iw, o->fdone, o->fsize);
        else op_bar(x + 3, r++, iw, o->done_files, o->files);
        const float secs = (now - o->t0) / 1e6f, rate = secs > 0.3f ? o->copied / secs : 0;
        char eta[16], rt[24];
        if (copying && rate > 0 && o->total >= o->done) hms(eta, sizeof(eta), (int64_t)((o->total - o->done) / rate));
        else strcpy(eta, "-:--:--");
        if (rate >= 1024 * 1024) snprintf(rt, sizeof(rt), "%.1f MB/s", rate / (1024 * 1024));
        else snprintf(rt, sizeof(rt), "%.0f KB/s", rate / 1024);
        if (copying) TEXT("ETA %s (%s)", eta, rt);
        else TEXT("Time %.1f s", secs);
        if (multi) {
            TEXT("Total: %lu of %lu files and folders", (unsigned long)o->done_files, (unsigned long)o->files);
            op_bar(x + 3, r++, iw, copying ? o->done : o->done_files, copying ? o->total : o->files);
        }
    }
#undef TEXT
#undef PATH
    const int sy = y + h - 3;                           // the line above the buttons
    putc_(x + 1, sy, 0xC3, K_BLACK, K_LGREY);
    fill_row(x + 2, sy, w - 4, 0xC4, K_BLACK, K_LGREY);
    putc_(x + w - 2, sy, 0xB4, K_BLACK, K_LGREY);
    static const char *const names[2] = {"&Skip", "&Abort"};      // RASPMETAL: their keys marked
    const int first = nb == 2 ? 0 : 1, bw = nb == 2 ? 8 + 1 + 9 : 9;
    put(x + 2, sy + 1, "", w - 4, K_BLACK, K_LGREY);
    for (int i = first, bx = x + (w - bw) / 2; i < 2; i++) {
        const bool f = i - first == o->focus;
        bx += put_button(bx, sy + 1, names[i], false, true, K_BLACK, f ? K_CYAN : K_LGREY) + 1;
    }
    present();
    o->draw_us += fmp_us() - now;
}

// An error: skip it (true) or stop everything (false)
static bool op_error(op_t *o, const char *what, const char *path, FRESULT r)
{
    if (o->skip_all) return true;
    static const char *const b[] = {"&Skip", "Skip a&ll", "&Abort"};
    char l1[120], l2[80];
    snprintf(l1, sizeof(l1), "Cannot %s %s", what, base(path));
    snprintf(l2, sizeof(l2), "%s", fr_text(r));
    dlg_t d = {.title = "Error", .lines = {l1, l2}, .nlines = 2, .buttons = b, .nbuttons = 3, .error = true};
    s_busy = false;
    int c = dialog(&d);
    s_busy = true;
    if (c == 1) o->skip_all = true;
    if (c == 2 || c < 0) o->abort = true;
    return !o->abort;
}

// Walk a path: sizes and file counts (folders included in the counts, as files)
static void count(op_t *o, const char *path, const FILINFO *fi)
{
    if (o->abort) return;
    if (!(fi->fattrib & AM_DIR)) {
        o->total += fi->fsize;
        o->files++;
        return;
    }
    o->files++;
    op_path(s_op_src, path);
    FF_DIR *d = malloc(sizeof(FF_DIR));
    FILINFO *c = malloc(sizeof(FILINFO));
    char *p = malloc(PATHLEN + 8);
    if (d && c && p && f_opendir(d, path) == FR_OK) {
        while (!o->abort && f_readdir(d, c) == FR_OK && c->fname[0]) {
            snprintf(p, PATHLEN + 8, "%s/%s", path, c->fname);
            count(o, p, c);
            op_path(s_op_src, path);
            op_draw(o, false);
        }
        f_closedir(d);
    }
    free(d);
    free(c);
    free(p);
}

static FRESULT copy_file(op_t *o, const char *src, const char *dst, const FILINFO *fi)
{
    FRESULT r = f_open(s_in, src, FA_READ);
    if (r != FR_OK) return r;
    r = f_open(s_out, dst, FA_WRITE | FA_CREATE_ALWAYS);
    if (r != FR_OK) {
        f_close(s_in);
        return r;
    }
#if FF_USE_EXPAND                                       // RASPMETAL: not in Circle's FatFs
    if (fi->fsize) f_expand(s_out, fi->fsize, 0);      // one run of clusters, if there is one
#endif
    o->fsize = (uint32_t)fi->fsize;
    o->fdone = 0;
    op_path(s_op_src, src);
    op_path(s_op_dst, dst);
    UINT br = 0, bw = 0;
    while (!o->abort && !o->skip) {
        int64_t t = fmp_us();
        r = f_read(s_in, o->buf, CHUNK, &br);
        int64_t t1 = fmp_us();
        o->rd_us += t1 - t;
        if (r != FR_OK || br == 0) break;
        r = f_write(s_out, o->buf, br, &bw);
        o->wr_us += fmp_us() - t1;
        if (r != FR_OK) break;
        if (bw < br) {
            r = FR_DENIED;                              // the card is full
            break;
        }
        o->fdone += br;
        o->done += br;
        o->copied += br;
        op_draw(o, false);
    }
    f_close(s_in);
    FRESULT rc = f_close(s_out);
    if (r == FR_OK) r = rc;
    if (r != FR_OK || o->abort || o->skip) {
        f_unlink(dst);                                  // no half copies
        if (o->skip) {                                  // skipped: its bytes count as done for the total
            o->skip = false;
            o->done += o->fsize - o->fdone;
            return FR_OK;
        }
        return o->abort ? FR_OK : r;
    }
    f_utime(dst, fi);                                   // keep the source's date and attributes
    f_chmod(dst, fi->fattrib, AM_RDO | AM_HID | AM_SYS | AM_ARC);
    return FR_OK;
}

// May src be written over dst? Asks according to the policy.
static bool may_replace(op_t *o, const char *dst, const FILINFO *src)
{
    FILINFO t;
    if (f_stat(dst, &t) != FR_OK) return true;
    if (t.fattrib & AM_DIR) return true;                // a folder: merged
    if (o->replace == REP_ALL) return true;
    if (o->replace == REP_NONE) return false;
    uint32_t ns = (uint32_t)src->fdate << 16 | src->ftime, nt = (uint32_t)t.fdate << 16 | t.ftime;
    if (o->replace == REP_NEWER) return ns > nt;
    if (o->replace == REP_SIZE) return src->fsize != t.fsize;
    // RASPMETAL: mc's rows, names and keys (4.8.33's, without Append, Reget and Smaller): this file, all files
    static const char *const b[] = {"&Yes", "&No", "A&ll", "&Older", "Non&e", "&Size differs", "&Abort"};
    char l1[120], l2[80], l3[80], a[32];
    snprintf(l1, sizeof(l1), "%s exists.", base(dst));
    num(a, sizeof(a), src->fsize);
    snprintf(l2, sizeof(l2), "New: %s B %04u-%02u-%02u %02u:%02u", a, 1980 + (src->fdate >> 9),
             (src->fdate >> 5) & 15, src->fdate & 31, src->ftime >> 11, (src->ftime >> 5) & 63);
    num(a, sizeof(a), t.fsize);
    snprintf(l3, sizeof(l3), "Old: %s B %04u-%02u-%02u %02u:%02u", a, 1980 + (t.fdate >> 9),
             (t.fdate >> 5) & 15, t.fdate & 31, t.ftime >> 11, (t.ftime >> 5) & 63);
    dlg_t d = {.title = "File exists", .lines = {l1, "", l2, l3}, .nlines = 4, .buttons = b, .nbuttons = 7,
               .rows = {"Overwrite this file?", "Overwrite all files?", ""}, .row_n = {2, 4, 1}, .nrows = 3};
    s_busy = false;
    const int c = dialog(&d);
    s_busy = true;
    switch (c) {
    case 0: return true;
    case 1: return false;
    case 2: o->replace = REP_ALL; return true;
    case 3: o->replace = REP_NEWER; return ns > nt;   // mc's Older: the old one older than the new
    case 4: o->replace = REP_NONE; return false;
    case 5: o->replace = REP_SIZE; return src->fsize != t.fsize;
    default: o->abort = true; return false;
    }
}

static void copy_tree(op_t *o, const char *src, const char *dst, const FILINFO *fi)
{
    if (o->abort) return;
    if (!(fi->fattrib & AM_DIR)) {
        if (may_replace(o, dst, fi)) {
            FRESULT r = copy_file(o, src, dst, fi);
            if (r != FR_OK) op_error(o, "copy", src, r);
        } else {
            o->done += fi->fsize;
        }
        o->done_files++;
        return;
    }
    FRESULT r = f_mkdir(dst);
    if (r != FR_OK && r != FR_EXIST) {
        op_error(o, "create", dst, r);
        return;
    }
    o->done_files++;
    FF_DIR *d = malloc(sizeof(FF_DIR));
    FILINFO *c = malloc(sizeof(FILINFO));
    char *s = malloc(2 * (PATHLEN + 8));
    if (d && c && s && f_opendir(d, src) == FR_OK) {
        char *t = s + PATHLEN + 8;
        while (!o->abort && f_readdir(d, c) == FR_OK && c->fname[0]) {
            snprintf(s, PATHLEN + 8, "%s/%s", src, c->fname);
            snprintf(t, PATHLEN + 8, "%s/%s", dst, c->fname);
            copy_tree(o, s, t, c);
        }
        f_closedir(d);
        f_utime(dst, fi);
    }
    free(d);
    free(c);
    free(s);
}

// The folder's entry number n (0 = first), read afresh: for loops that delete or move what they
// read, n = the entries skipped so far (they stay)
static bool nth_entry(FF_DIR *d, const char *dir, int n, FILINFO *out)
{
    if (f_opendir(d, dir) != FR_OK) return false;
    bool ok = false;
    for (int i = 0; i <= n; i++) {
        ok = f_readdir(d, out) == FR_OK && out->fname[0];
        if (!ok) break;
    }
    f_closedir(d);
    return ok;
}

static void delete_tree(op_t *o, const char *path, const FILINFO *fi)
{
    if (o->abort) return;
    if (fi->fattrib & AM_DIR) {
        FF_DIR *d = malloc(sizeof(FF_DIR));
        FILINFO *c = malloc(sizeof(FILINFO)), t;
        char *s = malloc(PATHLEN + 8);
        int skipped = 0;
        while (d && c && s && !o->abort && nth_entry(d, path, skipped, c)) {
            snprintf(s, PATHLEN + 8, "%s/%s", path, c->fname);
            delete_tree(o, s, c);
            if (f_stat(s, &t) == FR_OK) skipped++;
        }
        free(d);
        free(c);
        free(s);
        if (o->abort || skipped) return;                // a folder that is not empty stays
    }
    op_path(s_op_src, path);
    FRESULT r = f_unlink(path);
    if (r == FR_DENIED && (fi->fattrib & AM_RDO)) {     // read-only: as mc, after asking once for all
        f_chmod(path, 0, AM_RDO);
        r = f_unlink(path);
    }
    if (r != FR_OK && !op_error(o, "delete", path, r)) return;
    o->done += fi->fattrib & AM_DIR ? 0 : fi->fsize;
    o->done_files++;
    op_draw(o, false);
}

// Move: a rename on the same card; a folder onto an existing one is merged. RASPMETAL: between the card
// and an image (FatFs renames within one volume only), a copy, then the source deleted once its copy is whole
static void move_tree(op_t *o, const char *src, const char *dst, const FILINFO *fi)
{
    if (o->abort) return;
    op_path(s_op_src, src);
    op_path(s_op_dst, dst);
    const bool cross = path_slot(src) != path_slot(dst);     // two volumes (the card, an image, the other image)
    FILINFO t;
    bool exists = f_stat(dst, &t) == FR_OK;
    if ((fi->fattrib & AM_DIR) && ((exists && (t.fattrib & AM_DIR)) || (cross && !exists))) {
        if (!exists) {
            FRESULT r = f_mkdir(dst);
            if (r != FR_OK) {
                op_error(o, "create", dst, r);
                return;
            }
        }
        FF_DIR *d = malloc(sizeof(FF_DIR));
        FILINFO *c = malloc(sizeof(FILINFO));
        char *s = malloc(2 * (PATHLEN + 8));
        int skipped = 0;
        if (d && c && s) {
            char *u = s + PATHLEN + 8;
            while (!o->abort && nth_entry(d, src, skipped, c)) {
                snprintf(s, PATHLEN + 8, "%s/%s", src, c->fname);
                snprintf(u, PATHLEN + 8, "%s/%s", dst, c->fname);
                move_tree(o, s, u, c);
                if (f_stat(s, &t) == FR_OK) skipped++;          // not moved: it stays
            }
        }
        free(d);
        free(c);
        free(s);
        if (!o->abort && !skipped) f_unlink(src);               // removed only when emptied
        o->done_files++;
        return;
    }
    if (exists) {
        if (!may_replace(o, dst, fi)) {
            o->done_files++;
            return;
        }
        f_chmod(dst, 0, AM_RDO);
        f_unlink(dst);
    }
    if (cross) {
        FRESULT r = copy_file(o, src, dst, fi);
        if (r != FR_OK) op_error(o, "move", src, r);
        else if (!o->abort && !(fi->fattrib & AM_DIR) && f_stat(dst, &t) == FR_OK && t.fsize == fi->fsize) {
            f_chmod(src, 0, AM_RDO);
            f_unlink(src);
        }
        o->done_files++;
        op_draw(o, false);
        return;
    }
    FRESULT r = f_rename(src, dst);
    if (r != FR_OK) op_error(o, "move", src, r);
    o->done += fi->fattrib & AM_DIR ? 0 : fi->fsize;
    o->done_files++;
    op_draw(o, false);
}

// The sources: the selection, else the file under the cursor
static int sources(panel_t *p, int *idx, int max)
{
    int n = 0;
    for (int i = 0; i < p->n && n < max; i++)
        if (p->ent[i].sel) idx[n++] = i;
    if (!n && p->n && strcmp(p->ent[p->cur].name, "..")) idx[n++] = p->cur;
    return n;
}

static FILINFO ent_info(const ent_t *e)
{
    FILINFO fi = {0};
    fi.fsize = e->size;
    fi.fdate = e->fdate;
    fi.ftime = e->ftime;
    fi.fattrib = e->attr;
    return fi;
}

// A target typed by the user -> a card path ("/..."); relative to the panel's folder
static bool norm(const char *dir, const char *in, char *out, size_t len)
{
    char t[PATHLEN * 2];
    const char *s = in;
    size_t sl = strlen(CARD_ROOT);
    if (strncmp(s, CARD_ROOT, sl) == 0 && (s[sl] == '/' || !s[sl])) s += sl;
    if (!*s && s != in) s = "/";                        // RASPMETAL: "SD:" alone, the card's root
    if (*s == '/') snprintf(t, sizeof(t), "%s", s);
    else snprintf(t, sizeof(t), "%s/%s", dir, s);
    // components, with . and ..
    char *parts[64];
    int n = 0;
    char *save, *tok;
    for (tok = strtok_r(t, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        if (!strcmp(tok, ".")) continue;
        if (!strcmp(tok, "..")) {
            if (n) n--;
            continue;
        }
        if (n < 64) parts[n++] = tok;
    }
    size_t o = 0;
    out[0] = 0;
    for (int i = 0; i < n; i++) o += snprintf(out + o, len > o ? len - o : 0, "/%s", parts[i]);
    if (!n) strlcpy(out, "/", len);
    return o < len;
}

static void op_begin(op_t *o, const char *verb)
{
    memset(o, 0, sizeof(*o));
    o->verb = verb;
    o->t0 = fmp_us();
    s_busy = true;
}

static void op_end(op_t *o, const char *done_word)
{
    s_busy = false;
    float s = (fmp_us() - o->t0) / 1e6f;
    char a[32];
    num(a, sizeof(a), o->done);
    if (o->abort) message(K_LRED, "Stopped: %s B, %lu of %lu", a, (unsigned long)o->done_files, (unsigned long)o->files);
    else message(K_LGREEN, "%s %lu, %s B, %.1f s", done_word, (unsigned long)o->done_files, a, s);
    FM_LOG("fm_op op=%s files=%lu bytes=%llu ms=%.0f read_ms=%lld write_ms=%lld draw_ms=%lld abort=%d",
           o->verb, (unsigned long)o->done_files, (unsigned long long)o->done, s * 1000,
           (long long)(o->rd_us / 1000), (long long)(o->wr_us / 1000), (long long)(o->draw_us / 1000), o->abort);
    free(o->buf);
    free(s_out);
    s_out = NULL;
    reload_all();
    flush_input();
}

// RASPMETAL: the card's boot files (rmfiles' rule, fm_platform.h). An operation that would change one
// of the Pi's firmware files (bootcode.bin, start.elf, the .dtb...) is refused; one that would change a
// boot file (config.txt, cmdline.txt, kernel8.img... in the root; the Wi-Fi keys) is done only after a
// second yes, asked once (*asked). fp: a FatFs path the operation removes, renames or writes over.
static bool guard(const char *fp, const char *verb, bool *asked)
{
    const int hk = holds_image(fp);                     // RASPMETAL: an open image, or its folders
    if (hk >= 0) {
        char l1[120];
        snprintf(l1, sizeof(l1), "%s is open as a folder.", base(s_img[hk]));
        alert("Open image", l1, "Leave it first.");
        return false;
    }
    const int level = prot_path(fp);
    if (level == 0 || (level >= 2 && *asked)) return true;
    char l1[120];
    if (level == 1) {
        snprintf(l1, sizeof(l1), "%s is the Pi's firmware:", base(fp));
        alert("Protected", l1, "it can't be changed.");
        return false;
    }
    char l3[80];
    const char *rel = strchr(fp, ':');                  // RASPMETAL: the root's firmware/, the Wi-Fi chips'
    rel = rel ? rel + 1 : fp;
    while (*rel == '/') rel++;
    bool wifi = true;
    for (const char *f = "firmware"; *f; f++, rel++)
        if ((*rel >= 'A' && *rel <= 'Z' ? *rel + 32 : *rel) != *f) { wifi = false; break; }
    wifi = wifi && (*rel == '\0' || *rel == '/');
    snprintf(l1, sizeof(l1), wifi ? "%s is Wi-Fi's firmware:" : "%s is a boot file:", base(fp));
    snprintf(l3, sizeof(l3), "%s it anyway?", verb);
    dlg_t d = {.title = wifi ? "Wi-Fi file" : "Boot file",
               .lines = {l1, wifi ? "Wi-Fi may not work without it." : "the card may not start without it.", l3},
               .nlines = 3, .buttons = k_yes_no, .nbuttons = 2, .sel = 1, .error = true};
    *asked = dialog(&d) == 0;
    return *asked;
}

// F5 / F6: copy or move the sources to a folder (or, for one source, to a new name)
// RASPMETAL: from any panel to the other's folder (the tree's folder, R7, comes as a panel of one)
static void copy_or_move_p(panel_t *p, const panel_t *q, bool move)
{
    int *idx = s_idx, n = sources(p, idx, s_ent_max);
    if (!n) return;
    char target[PATHLEN], l1[120];
    shown(target, sizeof(target), q->dir);
    strlcat(target, "/", sizeof(target));
    if (n == 1) snprintf(l1, sizeof(l1), "%s \"%s\" to:", move ? "Move" : "Copy", p->ent[idx[0]].name);
    else snprintf(l1, sizeof(l1), "%s %d files and folders to:", move ? "Move" : "Copy", n);
    dlg_t d = {.title = move ? "Move or rename" : "Copy", .lines = {l1}, .nlines = 1, .buttons = k_ok_cancel,
               .nbuttons = 2, .input = target, .input_len = sizeof(target)};
    if (dialog(&d) != 0) return;
    char tdir[PATHLEN];
    bool trailing = target[0] && target[strlen(target) - 1] == '/';
    if (!norm(p->dir, target, tdir, sizeof(tdir))) {
        alert("Error", "That path is too long", NULL);
        return;
    }
    char fp[PATHLEN + 8];
    fpath(fp, sizeof(fp), tdir, NULL);
    FILINFO tfi;
    const char *itd = in_image(tdir);                  // RASPMETAL: an image's root, which f_stat refuses
    bool isdir = !strcmp(tdir, "/") || (itd && !strcmp(itd, "/")) || (f_stat(fp, &tfi) == FR_OK && (tfi.fattrib & AM_DIR));
    if (!isdir && (n > 1 || trailing)) {
        alert("Error", "The target folder does not exist:", target);
        return;
    }
    // RASPMETAL: the boot files it would move away or write over
    bool asked = false;
    for (int i = 0; i < n; i++) {
        char src[PATHLEN + 8], dst[PATHLEN + 8], dpath[PATHLEN + 260];
        fpath(src, sizeof(src), p->dir, p->ent[idx[i]].name);
        if (isdir) join(dpath, sizeof(dpath), tdir, p->ent[idx[i]].name);
        else strlcpy(dpath, tdir, sizeof(dpath));
        fpath(dst, sizeof(dst), dpath, NULL);
        FILINFO t;
        if ((move && !guard(src, "Move", &asked)) || (f_stat(dst, &t) == FR_OK && !guard(dst, "Write over", &asked)))
            return;
        if (holds_image(src) >= 0 && holds_image(src) == path_slot(dst)) {     // RASPMETAL
            alert("Error", "The open image cannot go into itself", p->ent[idx[i]].name);
            return;
        }
    }
    // RASPMETAL: a move between the card and an image copies, so it is counted and buffered as a copy
    const bool cross = move && image_slot(p->dir) != image_slot(tdir);    // two volumes
    op_t o;
    op_begin(&o, "Counting");
    if (!move || cross) {
        for (int i = 0; i < n && !o.abort; i++) {
            ent_t *e = &p->ent[idx[i]];
            char s[PATHLEN + 8];
            fpath(s, sizeof(s), p->dir, e->name);
            FILINFO fi = ent_info(e);
            count(&o, s, &fi);
        }
        o.buf = malloc(CHUNK);
        s_out = ram(sizeof(FIL));
        if (!o.buf || !s_out) {
            free(o.buf);
            free(s_out);
            s_out = NULL;
            s_busy = false;
            alert("Error", "Out of memory", NULL);
            return;
        }
    } else {
        o.files = n;
    }
    o.verb = move ? "Move" : "Copy";
    for (int i = 0; i < n && !o.abort; i++) {
        ent_t *e = &p->ent[idx[i]];
        char src[PATHLEN + 8], dst[PATHLEN + 8], dpath[PATHLEN + 260];
        fpath(src, sizeof(src), p->dir, e->name);
        if (isdir) join(dpath, sizeof(dpath), tdir, e->name);
        else strlcpy(dpath, tdir, sizeof(dpath));
        fpath(dst, sizeof(dst), dpath, NULL);
        size_t sl = strlen(src);
        if (!strcmp(src, dst)) {
            s_busy = false;
            alert("Error", move ? "That is where it is already" : "A file cannot be copied onto itself", e->name);
            s_busy = true;
            continue;
        }
        if (!strncmp(dst, src, sl) && dst[sl] == '/') {
            s_busy = false;
            alert("Error", "A folder cannot go inside itself", e->name);
            s_busy = true;
            continue;
        }
        FILINFO fi = ent_info(e);
        if (move) move_tree(&o, src, dst, &fi);
        else copy_tree(&o, src, dst, &fi);
    }
    op_draw(&o, true);
    op_end(&o, move ? "Moved" : "Copied");
}

static void copy_or_move(bool move)
{
    copy_or_move_p(&s_p[s_act], &s_p[!s_act], move);
}

static void make_dir(void)
{
    panel_t *p = &s_p[s_act];
    char name[128] = "";
    dlg_t d = {.title = "New folder", .lines = {"Name of the new folder:"}, .nlines = 1, .buttons = k_ok_cancel,
               .nbuttons = 2, .input = name, .input_len = sizeof(name)};
    if (dialog(&d) != 0 || !name[0]) return;
    char rel[PATHLEN], fp[PATHLEN + 8];
    if (!norm(p->dir, name, rel, sizeof(rel))) return;
    fpath(fp, sizeof(fp), rel, NULL);
    FRESULT r = f_mkdir(fp);
    if (r != FR_OK) {
        alert("Error", "Cannot create the folder:", fr_text(r));
        return;
    }
    load(p, base(rel));
    load(&s_p[!s_act], s_p[!s_act].n ? s_p[!s_act].ent[s_p[!s_act].cur].name : NULL);
    refresh_space();
}

static void delete_p(panel_t *p)                       // RASPMETAL: any panel's (the tree's, R7)
{
    int *idx = s_idx, n = sources(p, idx, s_ent_max);
    if (!n) return;
    char l1[120];
    bool dirs = false;
    for (int i = 0; i < n; i++) dirs |= (p->ent[idx[i]].attr & AM_DIR) != 0;
    if (n == 1) snprintf(l1, sizeof(l1), "Delete \"%s\"?", p->ent[idx[0]].name);
    else snprintf(l1, sizeof(l1), "Delete %d files and folders?", n);
    dlg_t d = {.title = "Delete", .lines = {l1, dirs ? "Folders go with everything inside." : NULL},
               .nlines = dirs ? 2 : 1, .buttons = k_yes_no, .nbuttons = 2, .error = true};
    if (dialog(&d) != 0) return;
    bool asked = false;                                 // RASPMETAL: the boot files
    for (int i = 0; i < n; i++) {
        char fp[PATHLEN + 8];
        fpath(fp, sizeof(fp), p->dir, p->ent[idx[i]].name);
        if (!guard(fp, "Delete", &asked)) return;
    }
    op_t o;
    op_begin(&o, "Counting");
    for (int i = 0; i < n && !o.abort; i++) {
        char s[PATHLEN + 8];
        fpath(s, sizeof(s), p->dir, p->ent[idx[i]].name);
        FILINFO fi = ent_info(&p->ent[idx[i]]);
        count(&o, s, &fi);
    }
    o.verb = "Delete";
    for (int i = 0; i < n && !o.abort; i++) {
        char s[PATHLEN + 8];
        fpath(s, sizeof(s), p->dir, p->ent[idx[i]].name);
        FILINFO fi = ent_info(&p->ent[idx[i]]);
        delete_tree(&o, s, &fi);
    }
    op_draw(&o, true);
    op_end(&o, "Deleted");
}

static void delete_sel(void)
{
    delete_p(&s_p[s_act]);
}

// Ctrl-Space: the size of the selected folders, else of the one under the cursor
static void dir_sizes(void)
{
    panel_t *p = &s_p[s_act];
    op_t o;
    op_begin(&o, "Counting");
    bool any = false;
    for (int pass = 0; pass < 2 && !any; pass++) {
        for (int i = 0; i < p->n && !o.abort; i++) {
            ent_t *e = &p->ent[i];
            bool want = pass == 0 ? e->sel : i == p->cur;
            if (!want || !(e->attr & AM_DIR) || !strcmp(e->name, "..")) continue;
            any = true;
            op_t c;
            op_begin(&c, "Counting");
            char s[PATHLEN + 8];
            fpath(s, sizeof(s), p->dir, e->name);
            FILINFO fi = ent_info(e);
            count(&c, s, &fi);
            if (c.abort) {
                o.abort = true;
                break;
            }
            if (e->sel && e->dsize > 0) p->selbytes -= e->dsize;
            e->dsize = (int64_t)c.total;
            if (e->sel) p->selbytes += e->dsize;
        }
    }
    s_busy = false;
    flush_input();
}

static void select_pattern(int mode)            // 0 select, 1 unselect, 2 invert
{
    panel_t *p = &s_p[s_act];
    char pat[64] = "*";
    if (mode < 2) {
        dlg_t d = {.title = mode ? "Unselect" : "Select", .lines = {"Files matching (* and ?):"}, .nlines = 1,
                   .buttons = k_ok_cancel, .nbuttons = 2, .input = pat, .input_len = sizeof(pat)};
        if (dialog(&d) != 0) return;
    }
    for (int i = 0; i < p->n; i++) {
        ent_t *e = &p->ent[i];
        if (e->attr & AM_DIR) continue;                 // files only, as mc
        if (mode == 2) set_sel(p, e, !e->sel);
        else if (wild(pat, e->name)) set_sel(p, e, mode == 0);
    }
}

static void quick_search(panel_t *p, int c)
{
    if (c == 8) {
        if (s_qsn) s_qs[--s_qsn] = 0;
        return;
    }
    uint8_t ch = to437(c);
    if (!ch || s_qsn >= (int)sizeof(s_qs) - 1) return;
    s_qs[s_qsn] = (char)ch;
    s_qs[s_qsn + 1] = 0;
    for (int k = 0; k < p->n; k++) {
        int i = (p->cur + k) % p->n;                    // from the cursor on, as mc
        if (strncasecmp(p->ent[i].name, s_qs, s_qsn + 1) == 0) {
            p->cur = i;
            s_qsn++;
            return;
        }
    }
    s_qs[s_qsn] = 0;                                    // no match: the character is dropped
}

static void swap_panels(void)
{
    panel_t t = s_p[0];
    s_p[0] = s_p[1];
    s_p[1] = t;
    const bool tr = s_tree[0];                          // RASPMETAL: a tree goes with its panel
    s_tree[0] = s_tree[1];
    s_tree[1] = tr;
    int k = s_tcur[0];
    s_tcur[0] = s_tcur[1];
    s_tcur[1] = k;
    k = s_ttop[0];
    s_ttop[0] = s_ttop[1];
    s_ttop[1] = k;
}

static void sort_by(panel_t *p, int key)
{
    const char *keep = p->n ? p->ent[p->cur].name : NULL;
    char k[256] = "";
    if (keep) strlcpy(k, keep, sizeof(k));
    if (p->sort == key) p->rev = !p->rev;
    else p->sort = key, p->rev = false;
    sort_panel(p);
    int i = find(p, k);
    p->cur = i >= 0 ? i : 0;
    message(K_LCYAN, "By %s%s", k_sort_names[p->sort], p->rev ? ", reversed" : "");
}

static void fm_close(void)
{
    s_on = false;
}

/* ---------- the tree (RASPMETAL: R7) ---------- */

// mc's directory tree: the folders known so far, each folder's subfolders read when it is opened
// (Right; F2 or Ctrl-R again), forgotten with F3. As a panel (the Left or Right menu's Tree) Enter sends
// the other panel there and the tree stays; as the Command menu's Directory tree, a box, Enter sends
// this panel there. F4: mc's dynamic navigation (its default: the parent, the siblings and the children
// shown; Left the parent, Right a child) or static (every folder known). Typing searches the rows shown.
typedef struct {
    int parent;                         // -1: the root
    int first, n;                       // the subfolders, once read: nodes first .. first + n - 1
    bool read, forgotten;
    char *name;                         // in s_tarena; "" the root
} tnode_t;

#define TREE_MAX 16384
#define TREE_ARENA (512 * 1024)
enum { TREE_BOX = 2 };                  // the cursors: the left panel's, the right's, the box's
static tnode_t *s_tn;
static int s_ntn;
static char *s_tarena;
static size_t s_tused;
static int *s_tvis;                     // the rows shown: their nodes, depths, lines
static uint8_t *s_tdep;
static uint64_t *s_tmask;
static bool *s_tlast;
static int s_ntvis;
static bool s_tdynamic = true;          // F4 (mc's default)
static char s_tqs[40];                  // typing: the search
static int s_tqsn;

static void tree_path(int i, char *out, size_t len)
{
    const char *parts[64];
    int n = 0;
    for (; i > 0 && n < 64; i = s_tn[i].parent) parts[n++] = s_tn[i].name;
    if (!n) {
        strlcpy(out, "/", len);
        return;
    }
    size_t o = 0;
    out[0] = 0;
    while (n--) o += snprintf(out + o, len > o ? len - o : 0, "/%s", parts[n]);
}

static int cmp_tnode(const void *a, const void *b)
{
    return cmp_ci(((const tnode_t *)a)->name, ((const tnode_t *)b)->name);
}

static void tree_reset(void)
{
    s_ntn = 1;
    s_tused = 1;
    s_tarena[0] = 0;
    s_tn[0] = (tnode_t){.parent = -1, .name = s_tarena};
    for (int c = 0; c < 3; c++) s_tcur[c] = s_ttop[c] = 0;
}

// A folder's subfolders, read now: a new run of nodes (a rescan leaves the old ones behind, unreached)
static void tree_read(int i)
{
    char path[PATHLEN], fp[PATHLEN + 8];
    tree_path(i, path, sizeof(path));
    fpath(fp, sizeof(fp), path, NULL);
    FF_DIR *d = malloc(sizeof(FF_DIR));
    FILINFO *fi = malloc(sizeof(FILINFO));
    const int first = s_ntn;
    int n = 0;
    if (d && fi && f_opendir(d, fp) == FR_OK) {
        while (f_readdir(d, fi) == FR_OK && fi->fname[0]) {
            if (!(fi->fattrib & AM_DIR)) continue;
            if (!s_hidden && (fi->fname[0] == '.' || (fi->fattrib & (AM_HID | AM_SYS)))) continue;
            const size_t l = strlen(fi->fname) + 1;
            if (s_ntn >= TREE_MAX || s_tused + l > TREE_ARENA) {
                message(K_LRED, "The tree is full.");
                break;
            }
            tnode_t *t = &s_tn[s_ntn++];
            *t = (tnode_t){.parent = i, .name = memcpy(s_tarena + s_tused, fi->fname, l)};
            s_tused += l;
            n++;
        }
        f_closedir(d);
    }
    free(d);
    free(fi);
    qsort(&s_tn[first], n, sizeof(tnode_t), cmp_tnode);
    s_tn[i].first = first;
    s_tn[i].n = n;
    s_tn[i].read = true;
}

// Still reached from the root (a rescan leaves the old subfolders behind)
static bool tree_alive(int i)
{
    for (; i > 0; i = s_tn[i].parent) {
        const tnode_t *p = &s_tn[s_tn[i].parent];
        if (i < p->first || i >= p->first + p->n) return false;
    }
    return true;
}

static void tree_rescan(int c)
{
    const int i = s_tcur[c];
    if (i == 0) {                                       // the root: everything anew
        tree_reset();
        tree_read(0);
        return;
    }
    tree_read(i);
    for (int k = 0; k < 3; k++)
        if (!tree_alive(s_tcur[k])) s_tcur[k] = i;
}

// A folder's node, read along its path; the nearest one known if it is not there
static int tree_find(const char *dir)
{
    if (!s_ntn) tree_reset();
    int i = 0;
    char t[PATHLEN];
    strlcpy(t, dir, sizeof(t));
    char *save, *tok;
    for (tok = strtok_r(t, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        if (!s_tn[i].read) tree_read(i);
        int k = -1;
        for (int j = 0; j < s_tn[i].n && k < 0; j++)
            if (!cmp_ci(s_tn[s_tn[i].first + j].name, tok)) k = s_tn[i].first + j;
        if (k < 0) break;
        s_tn[k].forgotten = false;
        i = k;
    }
    if (!s_tn[i].read) tree_read(i);
    return i;
}

static void tree_dfs(int i, int depth, uint64_t mask, bool last, int cur, int top)
{
    if (s_ntvis >= TREE_MAX) return;
    const int v = s_ntvis++;
    s_tvis[v] = i;
    s_tdep[v] = (uint8_t)(depth < 63 ? depth : 63);
    s_tmask[v] = mask;
    s_tlast[v] = last;
    if (!s_tn[i].read || (s_tdynamic && i != top && i != cur)) return;
    int lastc = -1;
    for (int j = 0; j < s_tn[i].n; j++)
        if (!s_tn[s_tn[i].first + j].forgotten) lastc = s_tn[i].first + j;
    for (int j = 0; j < s_tn[i].n; j++) {
        const int k = s_tn[i].first + j;
        if (s_tn[k].forgotten) continue;
        tree_dfs(k, depth + 1, depth >= 1 && depth < 63 && !last ? mask | 1ull << depth : mask, k == lastc, cur, top);
    }
}

// The rows shown for cursor c: static, every folder known from the root; dynamic, the cursor's parent,
// its children (the cursor and its siblings) and the cursor's own children. Returns the cursor's row.
static int tree_rows(int c)
{
    const int cur = s_tcur[c], top = s_tdynamic && cur > 0 ? s_tn[cur].parent : 0;
    s_ntvis = 0;
    tree_dfs(top, 0, 0, true, cur, top);
    for (int v = 0; v < s_ntvis; v++)
        if (s_tvis[v] == cur) return v;
    s_tcur[c] = top;
    return 0;
}

// The tree in a rectangle of cells
static void tree_draw(int x, int y, int w, int h, int c, bool active, int fg, int bg)
{
    const int r = tree_rows(c);
    if (r < s_ttop[c]) s_ttop[c] = r;
    if (r >= s_ttop[c] + h) s_ttop[c] = r - h + 1;
    if (s_ttop[c] > s_ntvis - h) s_ttop[c] = s_ntvis - h;
    if (s_ttop[c] < 0) s_ttop[c] = 0;
    for (int row = 0; row < h; row++) {
        const int v = s_ttop[c] + row;
        char line[PATHLEN + 140];
        line[0] = 0;
        if (v < s_ntvis) {
            const int d = s_tdep[v];
            size_t o = 0;
            if (d == 0) {
                char path[PATHLEN];
                tree_path(s_tvis[v], path, sizeof(path));
                o = snprintf(line, sizeof(line), "%s", path);
            } else {
                for (int k = 1; k < d && o + 2 < sizeof(line); k++) {
                    line[o++] = s_tmask[v] & (1ull << k) ? (char)0xB3 : ' ';
                    line[o++] = ' ';
                }
                line[o++] = s_tlast[v] ? (char)0xC0 : (char)0xC3;     // └ ├
                line[o++] = (char)0xC4;                                  // ─
                snprintf(line + o, sizeof(line) - o, "%s", s_tn[s_tvis[v]].name);
            }
        }
        const bool on = v == r && active;
        char cut[MAXCOLS + 1];
        fit(cut, line, w);
        put(x, y + row, cut, w, on ? K_BLACK : fg, on ? K_CYAN : bg);
    }
}

// RASPMETAL (R9): a click on a tree's rows (from row y0, h of them): the cursor there; true on a
// double click
static bool tree_click(int c, int x0, int w, int y0, int h, const in_t *in)
{
    if (!in->mouse || !(in->mclick & 1) || in->mx < x0 || in->mx >= x0 + w || in->my < y0 || in->my >= y0 + h)
        return false;
    tree_rows(c);
    const int v = s_ttop[c] + in->my - y0;
    if (v >= s_ntvis) return false;
    s_tcur[c] = s_tvis[v];
    return in->mdouble;
}

// Enter in a tree panel: the other panel to its folder; the tree stays
static void tree_enter(int c)
{
    panel_t *q = &s_p[!c];
    tree_path(s_tcur[c], q->dir, sizeof(q->dir));
    s_tree[!c] = false;
    load(q, NULL);
}

static void tree_panel(int x0, int i, bool active)
{
    frame(x0, s_tdynamic ? "Tree" : "Tree (static)", active);
    tree_draw(x0 + 1, 1, PW - 2, R_SEP - 1, i, active, K_WHITE, K_BLUE);
    char buf[PATHLEN + 16];
    if (active && s_tqsn) {
        snprintf(buf, sizeof(buf), "Search: %s", s_tqs);
        put(x0 + 1, R_STAT, buf, PW - 2, K_BLACK, K_CYAN);
    } else if (active && s_msg[0] && fmp_us() < s_msg_until) {
        put(x0 + 1, R_STAT, s_msg, PW - 2, s_msg_col, K_BLUE);
    } else {
        char path[PATHLEN], cut[MAXCOLS + 1];
        tree_path(s_tcur[i], path, sizeof(path));
        shown(buf, sizeof(buf), path);
        fit_end(cut, buf, PW - 2);
        put(x0 + 1, R_STAT, cut, PW - 2, K_LGREY, K_BLUE);
    }
    if (s_total) {
        snprintf(buf, sizeof(buf), " %lluM/%lluM ", (unsigned long long)(s_free >> 20), (unsigned long long)(s_total >> 20));
        put(x0 + PW - 2 - (int)strlen(buf), R_BOT, buf, (int)strlen(buf), K_LGREY, K_BLUE);
    }
}

static const char *const k_keys_tree[12] = {"Help", "Rescan", "Forget", "Static", "Copy", "RenMov", "Mkdir", "Delete",
                                            "Menu", "Quit", "Mode", "Vid"};
static const char *const k_keys_tree4[12] = {"Help", "Scan", "Frgt", "Stat", "Copy", "Move", "MkDr", "Del", "Menu",
                                             "Quit", "Mode", "Vid"};
static const char *const k_keys_tree3[12] = {"Hlp", "Scn", "Fgt", "Sta", "Cpy", "Mov", "Mkd", "Del", "Mnu", "Qt",
                                             "Mod", "Vid"};

static void tree_keybar(void)
{
    static const char *k[12], *k4[12];
    memcpy(k, k_keys_tree, sizeof(k));
    memcpy(k4, k_keys_tree4, sizeof(k4));
    k[3] = s_tdynamic ? "Static" : "Dynamc";
    k4[3] = s_tdynamic ? "Stat" : "Dyn";
    draw_keybar(k, k4, k_keys_tree3);
}

// The tree's folder as a panel of one, for the operations (copy, move, delete)
static void tree_as_panel(int node, panel_t *tp, ent_t *e)
{
    memset(tp, 0, sizeof(*tp));
    tree_path(s_tn[node].parent >= 0 ? s_tn[node].parent : 0, tp->dir, sizeof(tp->dir));
    memset(e, 0, sizeof(*e));
    e->name = s_tn[node].name;
    e->attr = AM_DIR;
    e->dsize = -1;
    tp->ent = e;
    tp->n = 1;
}

static void tree_mkdir(int c)
{
    char name[128] = "", path[PATHLEN], rel[PATHLEN], fp[PATHLEN + 8];
    dlg_t d = {.title = "New folder", .lines = {"Name of the new folder:"}, .nlines = 1, .buttons = k_ok_cancel,
               .nbuttons = 2, .input = name, .input_len = sizeof(name)};
    if (dialog(&d) != 0 || !name[0]) return;
    tree_path(s_tcur[c], path, sizeof(path));
    if (!norm(path, name, rel, sizeof(rel))) return;
    fpath(fp, sizeof(fp), rel, NULL);
    FRESULT r = f_mkdir(fp);
    if (r != FR_OK) {
        alert("Error", "Cannot create the folder:", fr_text(r));
        return;
    }
    tree_rescan(c);
    reload_all();
}

// The tree's keys (a panel's, or the box's): true when it took the input. *enter: Enter (or the pad's
// A, a double click) on the cursor's folder; *leave: Esc, F10 or the pad's B in the box; *tab: Tab in a
// panel
static bool tree_keys(in_t *in, int c, int rows, bool box, bool *enter, bool *leave, bool *tab)
{
    *enter = *leave = *tab = false;
    tree_rows(c);
    int r = 0;
    while (r < s_ntvis && s_tvis[r] != s_tcur[c]) r++;
    const int cur = s_tcur[c];
    bool moved = false, took = false;
    if (rep(in, KEY_UP, B_UP)) r--, moved = true;
    if (rep(in, KEY_DOWN, B_DOWN)) r++, moved = true;
    if (rep(in, KEY_PGUP, B_LB)) r -= rows - 1, moved = true;
    if (rep(in, KEY_PGDN, B_RB)) r += rows - 1, moved = true;
    if (kp(in, KEY_HOME)) r = 0, moved = true;
    if (kp(in, KEY_END)) r = s_ntvis - 1, moved = true;
    if (moved) {
        r = r < 0 ? 0 : r >= s_ntvis ? s_ntvis - 1 : r;
        s_tcur[c] = s_tvis[r];
    }
    if (kp(in, KEY_LEFT) || (box && (in->btn & B_LEFT)) || (!box && (in->btn & B_B))) {   // the parent
        if (cur > 0) s_tcur[c] = s_tn[cur].parent;
        moved = true;
    }
    if (kp(in, KEY_RIGHT) || (box && (in->btn & B_RIGHT))) {                 // a child: read, the first
        if (!s_tn[cur].read) tree_read(cur);
        for (int j = 0; j < s_tn[cur].n; j++)
            if (!s_tn[s_tn[cur].first + j].forgotten) {
                s_tcur[c] = s_tn[cur].first + j;
                break;
            }
        moved = true;
    }
    if (moved || in->btn) s_tqsn = 0, s_tqs[0] = 0;
    if (in->ctrl && kp(in, 0x15)) tree_rescan(c), took = true;                // Ctrl-R
    if (!in->ctrl && !in->alt) {
        if (kp(in, KEY_F(2))) tree_rescan(c), took = true;
        if (kp(in, KEY_F(3)) && cur > 0) {                                     // forget
            s_tn[cur].forgotten = true;
            s_tcur[c] = s_tn[cur].parent;
            took = true;
        }
        if (kp(in, KEY_F(4))) s_tdynamic = !s_tdynamic, took = true;
        if ((kp(in, KEY_F(5)) || kp(in, KEY_F(6))) && cur > 0) {             // copy, move to the other panel
            panel_t tp;
            ent_t e;
            tree_as_panel(cur, &tp, &e);
            const int other = box ? !s_act : !c;
            const bool move = kp(in, KEY_F(6));
            copy_or_move_p(&tp, &s_p[other], move);
            if (move) {
                s_tcur[c] = s_tn[cur].parent;
                tree_rescan(c);
            }
            took = true;
        }
        if (kp(in, KEY_F(7))) tree_mkdir(c), took = true;
        if ((kp(in, KEY_F(8)) || kp(in, KEY_DEL)) && cur > 0) {
            panel_t tp;
            ent_t e;
            tree_as_panel(cur, &tp, &e);
            delete_p(&tp);
            char path[PATHLEN], fp[PATHLEN + 8];
            FILINFO fi;
            tree_path(cur, path, sizeof(path));
            fpath(fp, sizeof(fp), path, NULL);
            if (f_stat(fp, &fi) != FR_OK) {                                    // gone: its parent read again
                s_tcur[c] = s_tn[cur].parent;
                tree_rescan(c);
            }
            took = true;
        }
        if (box && kp(in, KEY_F(10))) *leave = true;
    }
    if (in->btn & B_A) *enter = true;
    if (box && (in->btn & B_B)) *leave = true;
    int ch;
    while ((ch = getch()) >= 0) {
        if (in->ctrl || in->alt) continue;
        if (ch == '\r') *enter = true;
        else if (ch == 27) {
            if (s_tqsn) s_tqsn = 0, s_tqs[0] = 0;
            else if (box) *leave = true;
        } else if (ch == 8) {
            if (s_tqsn) s_tqs[--s_tqsn] = 0;
        } else if (ch == '\t') {
            *tab = !box;
        } else {
            const uint8_t b = to437(ch);
            if (!b || s_tqsn >= (int)sizeof(s_tqs) - 1) continue;
            s_tqs[s_tqsn] = (char)b;
            s_tqs[s_tqsn + 1] = 0;
            tree_rows(c);
            int from = 0;
            while (from < s_ntvis && s_tvis[from] != s_tcur[c]) from++;
            for (int k = 0; k < s_ntvis; k++) {                                // from the cursor on, as mc
                const int v = (from + k) % s_ntvis;
                if (strncasecmp(s_tn[s_tvis[v]].name, s_tqs, s_tqsn + 1) == 0) {
                    s_tcur[c] = s_tvis[v];
                    s_tqsn++;
                    break;
                }
            }
            s_tqs[s_tqsn] = 0;
        }
        took = true;
    }
    return took || moved || *enter || *leave;
}

// The Command menu's Directory tree: a box over the panels; Enter sends the active panel there
static void dir_tree(void)
{
    s_tcur[TREE_BOX] = tree_find(s_p[s_act].dir);
    s_ttop[TREE_BOX] = 0;
    s_tqsn = 0;
    flush_input();
    const int w = COLS - 2 < 76 ? COLS - 2 : 76, h = ROWS - 2, x = (COLS - w) / 2, y = 0;
    for (;;) {
        if (!s_on) return;
        s_bg();
        draw_box(x, y, w, h, s_tdynamic ? "Directory tree" : "Directory tree (static)", K_BLACK, K_LGREY);
        tree_draw(x + 3, y + 1, w - 6, h - 3, TREE_BOX, true, K_BLACK, K_LGREY);
        char path[PATHLEN], buf[PATHLEN + 16], cut[MAXCOLS + 1];
        if (s_tqsn) snprintf(buf, sizeof(buf), "Search: %s", s_tqs);
        else tree_path(s_tcur[TREE_BOX], path, sizeof(path)), shown(buf, sizeof(buf), path);
        fit_end(cut, buf, w - 6);
        put(x + 3, y + h - 2, cut, w - 6, K_BLUE, K_LGREY);
        tree_keybar();
        present();
        in_t in;
        read_in(&in);
        bool enter, leave, tab;
        tree_keys(&in, TREE_BOX, h - 3, true, &enter, &leave, &tab);
        if (tree_click(TREE_BOX, x + 3, w - 6, y + 1, h - 3, &in)) enter = true;   // R9: a double click
        if (in.mouse && (in.mclick & 1) && (in.mx < x || in.mx >= x + w || in.my >= y + h)) leave = true;
        if (leave) break;
        if (enter) {
            panel_t *p = &s_p[s_act];
            tree_path(s_tcur[TREE_BOX], p->dir, sizeof(p->dir));
            load(p, NULL);
            break;
        }
    }
    s_tqsn = 0;
    flush_input();
}

/* ---------- mc's menu bar (RASPMETAL: R8) ---------- */

// F9 (a pad's north or Home, a click on the top row): Left, File, Command, Options, Right along the
// top. Left and Right act on their own panel; File on the active panel's selection or file; Command
// and Options on the rest. Each item shows its key and a letter that does it.
enum { C_NONE, C_LISTING, C_BRIEF, C_INFO, C_QUICK, C_TREE, C_SNAME, C_SEXT, C_SDATE, C_SSIZE, C_RESCAN,
       C_VIEW, C_EDIT, C_NEWFILE, C_COPY, C_MOVE, C_MKDIR, C_DELETE, C_SELECT, C_UNSELECT, C_INVERT, C_EXIT,
       C_DIRTREE, C_SWAP, C_SIZES, C_OTHERHERE, C_OTHERCUR, C_MODE, C_VIDEO, C_KEYBOARD, C_HIDDEN, C_HELP };

typedef struct {
    const char *label, *key;            // label: '&' before its letter; NULL: a line
    int cmd;
} mitem_t;

static const mitem_t k_m_panel[] = {
    {"&File listing", "", C_LISTING}, {"&Brief listing", "Alt-T", C_BRIEF}, {"&Info", "F2", C_INFO},
    {"&Quick view", "Ctrl-Q", C_QUICK}, {"&Tree", "", C_TREE}, {NULL, NULL, 0},
    {"Sort by &name", "Ctrl-F3", C_SNAME}, {"Sort by &extension", "Ctrl-F4", C_SEXT},
    {"Sort by &date", "Ctrl-F5", C_SDATE}, {"Sort by si&ze", "Ctrl-F6", C_SSIZE}, {NULL, NULL, 0},
    {"&Rescan", "Ctrl-R", C_RESCAN},
};
static const mitem_t k_m_file[] = {
    {"&View", "F3", C_VIEW}, {"&Edit", "F4", C_EDIT}, {"&New file", "Shift-F4", C_NEWFILE}, {NULL, NULL, 0},
    {"&Copy", "F5", C_COPY}, {"&Rename/Move", "F6", C_MOVE}, {"&Mkdir", "F7", C_MKDIR}, {"&Delete", "F8", C_DELETE},
    {NULL, NULL, 0}, {"&Select group", "KP +", C_SELECT}, {"&Unselect group", "KP -", C_UNSELECT},
    {"&Invert selection", "KP *", C_INVERT}, {NULL, NULL, 0}, {"E&xit", "F10", C_EXIT},
};
static const mitem_t k_m_command[] = {
    {"&Directory tree", "", C_DIRTREE}, {"&Swap panels", "Ctrl-U", C_SWAP},
    {"Show directory si&zes", "Ctrl-Space", C_SIZES}, {NULL, NULL, 0},
    {"Other panel: t&his folder", "Alt-I", C_OTHERHERE}, {"Other panel: the c&ursor's", "Alt-O", C_OTHERCUR},
};
static const mitem_t k_m_options[] = {
    {"&Text size", "F11", C_MODE}, {"&Video mode", "F12", C_VIDEO}, {"&Keyboard: US", "", C_KEYBOARD},
    {"&Hidden files", "Alt-.", C_HIDDEN}, {NULL, NULL, 0}, {"Ke&ys", "F1", C_HELP},
};

static const char *const k_m_titles[5] = {"Left", "File", "Command", "Options", "Right"};
static const mitem_t *const k_m_items[5] = {k_m_panel, k_m_file, k_m_command, k_m_options, k_m_panel};
static const int k_m_counts[5] = {sizeof(k_m_panel) / sizeof(k_m_panel[0]), sizeof(k_m_file) / sizeof(k_m_file[0]),
                                  sizeof(k_m_command) / sizeof(k_m_command[0]),
                                  sizeof(k_m_options) / sizeof(k_m_options[0]), sizeof(k_m_panel) / sizeof(k_m_panel[0])};

static const char *menu_label(const mitem_t *it)
{
    if (it->cmd == C_KEYBOARD) return fmp_keyboard() ? "&Keyboard: Spanish" : "&Keyboard: US";
    return it->label;
}

// What is on now: a mark beside the item (pi: the Left or Right menu's panel)
static bool menu_checked(int cmd, int pi)
{
    const panel_t *p = &s_p[pi];
    const bool other = (s_info || s_qview) && pi != s_act;
    switch (cmd) {
    case C_LISTING: return !s_tree[pi] && !other && !p->brief;
    case C_BRIEF: return !s_tree[pi] && !other && p->brief;
    case C_INFO: return !s_tree[pi] && s_info && pi != s_act;
    case C_QUICK: return !s_tree[pi] && s_qview && pi != s_act;
    case C_TREE: return s_tree[pi];
    case C_SNAME: case C_SEXT: case C_SDATE: case C_SSIZE: return p->sort == cmd - C_SNAME;
    case C_HIDDEN: return s_hidden;
    }
    return false;
}

static int s_mx[5];                     // the titles' columns (the bar as last drawn; the mouse's)

static void menu_titles(void)                           // the titles spread along the row, as mc's
{
    int total = 0;
    for (int k = 0; k < 5; k++) total += (int)strlen(k_m_titles[k]) + 2;
    const int gap = COLS > total ? (COLS - total) / 6 : 0;
    for (int k = 0, x = gap; k < 5; k++) {
        s_mx[k] = x;
        x += (int)strlen(k_m_titles[k]) + 2 + gap;
    }
}

static int menu_title_at(int x)                         // the title at column x, or the one before it
{
    menu_titles();
    int m = 0;
    for (int k = 0; k < 5; k++)
        if (x >= s_mx[k]) m = k;
    return m;
}

static void menu_bar_draw(int m)
{
    menu_titles();
    put(0, 0, "", COLS, K_BLACK, K_CYAN);
    for (int k = 0; k < 5; k++) {
        char t[16];
        const int n = snprintf(t, sizeof(t), " %s ", k_m_titles[k]);
        put(s_mx[k], 0, t, n, k == m ? K_WHITE : K_BLACK, k == m ? K_BLACK : K_CYAN);
    }
}

// The menu m's box, below its title; returns its rectangle
static void menu_box_draw(int m, int sel, int pi, int *bx, int *bw)
{
    const mitem_t *items = k_m_items[m];
    const int n = k_m_counts[m];
    int lw = 0, kw = 0;
    for (int i = 0; i < n; i++) {
        if (!items[i].label) continue;
        const int l = (int)strlen(menu_label(&items[i])) - 1, k = (int)strlen(items[i].key);
        lw = l > lw ? l : lw;
        kw = k > kw ? k : kw;
    }
    int w = 2 + 1 + lw + (kw ? 2 + kw : 0) + 1 + 2, x = s_mx[m];
    if (w > COLS) w = COLS;
    if (x + w > COLS) x = COLS - w;
    *bx = x;
    *bw = w;
    draw_box(x, 1, w, n + 2, "", K_BLACK, K_CYAN);
    for (int i = 0; i < n; i++) {
        const int y = 2 + i;
        if (!items[i].label) {
            putc_(x + 1, y, 0xC3, K_BLACK, K_CYAN);
            fill_row(x + 2, y, w - 4, 0xC4, K_BLACK, K_CYAN);
            putc_(x + w - 2, y, 0xB4, K_BLACK, K_CYAN);
            continue;
        }
        const bool on = i == sel;
        const int fg = on ? K_WHITE : K_BLACK, bg = on ? K_BLACK : K_CYAN, hot = hot_fg(bg);  // RASPMETAL: red
        put(x + 2, y, menu_checked(items[i].cmd, pi) ? "*" : "", w - 4, fg, bg);
        int cx = x + 3;
        for (const char *s = menu_label(&items[i]); *s && cx < x + w - 2; s++) {
            if (*s == '&' && s[1]) {
                putc_(cx++, y, (uint8_t)*++s, hot, bg);
                continue;
            }
            putc_(cx++, y, (uint8_t)*s, fg, bg);
        }
        const int kl = (int)strlen(items[i].key);
        if (kl) put(x + w - 3 - kl, y, items[i].key, kl, fg, bg);
    }
}

static int menu_next(int m, int sel, int dir)           // the next item that is not a line
{
    const int n = k_m_counts[m];
    for (int k = 0; k < n; k++) {
        sel = (sel + dir + n) % n;
        if (k_m_items[m][sel].label) return sel;
    }
    return sel;
}

// Returns the command chosen (C_NONE: closed); *m: the menu (0 Left ... 4 Right)
static int menu_bar(int *m)
{
    int sel = menu_next(*m, -1, 1);
    flush_input();
    for (;;) {
        if (!s_on) return C_NONE;
        const int pi = *m == 0 ? 0 : *m == 4 ? 1 : s_act;
        s_bg();
        menu_bar_draw(*m);
        int bx, bw;
        menu_box_draw(*m, sel, pi, &bx, &bw);
        present();
        in_t in;
        read_in(&in);
        if (kp(&in, KEY_LEFT) || (in.btn & B_LEFT)) *m = (*m + 4) % 5, sel = menu_next(*m, -1, 1);
        if (kp(&in, KEY_RIGHT) || (in.btn & B_RIGHT)) *m = (*m + 1) % 5, sel = menu_next(*m, -1, 1);
        if (rep(&in, KEY_UP, B_UP)) sel = menu_next(*m, sel, -1);
        if (rep(&in, KEY_DOWN, B_DOWN)) sel = menu_next(*m, sel, 1);
        if (kp(&in, KEY_HOME)) sel = menu_next(*m, -1, 1);
        if (kp(&in, KEY_END)) sel = menu_next(*m, 0, -1);
        if (in.btn & B_A) return k_m_items[*m][sel].cmd;
        if (in.btn & (B_B | B_Y | B_HOME)) return C_NONE;
        if (kp(&in, KEY_F(9)) || kp(&in, KEY_F(10))) return C_NONE;
        if (in.mouse && (in.mclick & 1)) {              // R9: a title, an item, or away
            if (in.my == 0) {
                *m = menu_title_at(in.mx);
                sel = menu_next(*m, -1, 1);
                continue;
            }
            const int i = in.my - 2;
            if (in.mx > bx && in.mx < bx + bw - 1 && i >= 0 && i < k_m_counts[*m]) {
                if (k_m_items[*m][i].label) return k_m_items[*m][i].cmd;
                continue;
            }
            return C_NONE;
        }
        int c;
        while ((c = getch()) >= 0) {
            if (c == '\r') return k_m_items[*m][sel].cmd;
            if (c == 27) return C_NONE;
            for (int i = 0; i < k_m_counts[*m]; i++) {        // an item's letter
                const char *a = k_m_items[*m][i].label ? strchr(menu_label(&k_m_items[*m][i]), '&') : NULL;
                if (a && lower((uint8_t)a[1]) == lower(c)) return k_m_items[*m][i].cmd;
            }
        }
    }
}

static void toggle_keyboard(void)
{
    fmp_set_keyboard(!fmp_keyboard());
    fmp_set_setting("keyboard", fmp_keyboard() ? "es" : "us");
    toast(fmp_keyboard() ? "Keyboard: Spanish" : "Keyboard: US");
}

// Alt-O, Alt-I: the cursor's folder (or this folder) in the other panel
static void other_panel_here(bool cursor)
{
    panel_t *p = &s_p[s_act], *q = &s_p[!s_act];
    const ent_t *e = p->n ? &p->ent[p->cur] : NULL;
    char d[PATHLEN];
    if (s_tree[s_act]) tree_path(s_tcur[s_act], d, sizeof(d));
    else if (cursor && e && (e->attr & AM_DIR) && strcmp(e->name, "..")) join(d, sizeof(d), p->dir, e->name);
    else strlcpy(d, p->dir, sizeof(d));
    strlcpy(q->dir, d, sizeof(q->dir));
    s_tree[!s_act] = false;
    load(q, NULL);
}

static void do_cmd(int cmd, int pi)
{
    panel_t *p = &s_p[s_act];
    const bool file = !s_tree[s_act] && p->n && !(p->ent[p->cur].attr & AM_DIR);
    switch (cmd) {
    case C_LISTING:
    case C_BRIEF:
        s_tree[pi] = false;
        if (pi != s_act) s_info = s_qview = false;
        s_p[pi].brief = cmd == C_BRIEF;
        break;
    case C_INFO:
    case C_QUICK: {
        const bool on = (cmd == C_INFO ? s_info : s_qview) && pi != s_act && !s_tree[pi];
        s_tree[pi] = false;
        s_info = s_qview = false;
        if (on) break;                                  // again: its listing
        if (pi == s_act) s_act = !pi;                   // that panel shows the other's file
        if (s_tree[s_act]) s_tree[s_act] = false;
        if (cmd == C_INFO) s_info = true;
        else s_qview = true;
        break;
    }
    case C_TREE:
        s_tree[pi] = !s_tree[pi];
        if (s_tree[pi]) {
            s_tcur[pi] = tree_find(s_p[pi].dir);
            s_ttop[pi] = 0;
            s_act = pi;
            s_info = s_qview = false;
        }
        break;
    case C_SNAME: case C_SEXT: case C_SDATE: case C_SSIZE: sort_by(&s_p[pi], cmd - C_SNAME); break;
    case C_RESCAN:
        if (s_tree[pi]) tree_rescan(pi);
        else load(&s_p[pi], s_p[pi].n ? s_p[pi].ent[s_p[pi].cur].name : NULL), refresh_space();
        break;
    case C_VIEW: if (file) view_file(p, &p->ent[p->cur]); break;
    case C_EDIT: if (file) edit_file(p->dir, p->ent[p->cur].name); break;
    case C_NEWFILE: new_file(); break;
    case C_COPY: copy_or_move(false); break;
    case C_MOVE: copy_or_move(true); break;
    case C_MKDIR: if (s_tree[s_act]) tree_mkdir(s_act); else make_dir(); break;
    case C_DELETE: delete_sel(); break;
    case C_SELECT: select_pattern(0); break;
    case C_UNSELECT: select_pattern(1); break;
    case C_INVERT: select_pattern(2); break;
    case C_EXIT: fm_close(); break;
    case C_DIRTREE: dir_tree(); break;
    case C_SWAP: swap_panels(); break;
    case C_SIZES: dir_sizes(); break;
    case C_OTHERHERE: other_panel_here(false); break;
    case C_OTHERCUR: other_panel_here(true); break;
    case C_MODE: next_mode(); break;
    case C_VIDEO: video_menu(); break;
    case C_KEYBOARD: toggle_keyboard(); break;
    case C_HIDDEN: s_hidden = !s_hidden; reload_all(); break;
    case C_HELP: help(); break;
    }
}

// F9: the menu bar on the active panel's side (mc's)
static void menu_f9(void)
{
    int m = s_act ? 4 : 0;
    const int cmd = menu_bar(&m);
    if (cmd != C_NONE) do_cmd(cmd, m == 0 ? 0 : m == 4 ? 1 : s_act);
}

// A click on the top row: the menu bar, on the menu there (mc's)
static void menu_at(int x)
{
    int m = menu_title_at(x);
    const int cmd = menu_bar(&m);
    if (cmd != C_NONE) do_cmd(cmd, m == 0 ? 0 : m == 4 ? 1 : s_act);
}

// RASPMETAL: the mouse in the panels (R9, mc's): a left click picks a file and its panel, a double click
// opens it, a right click marks it; in a tree, a folder, a double click sending the other panel there
static void panel_click(in_t *in)
{
    const int mx = in->mx, my = in->my;
    if (my == 0) {
        if (in->mclick & 1) menu_at(mx);
        return;
    }
    if (my < 1 || my >= R_SEP) return;
    const int pi = mx < PW ? 0 : 1;
    if (!s_tree[pi] && (s_info || s_qview) && pi != s_act) return;    // the info or quick view panel
    s_act = pi;
    if (s_tree[pi]) {
        if (tree_click(pi, pi * PW + 1, PW - 2, 1, R_SEP - 1, in)) tree_enter(pi);
        return;
    }
    panel_t *p = &s_p[pi];
    if (my < 2 || my >= 2 + LROWS) return;
    int i = p->top + my - 2;
    if (p->brief && mx - pi * PW - 1 > (PW - 3) / 2) i += LROWS;
    if (i >= p->n) return;
    p->cur = i;
    s_qsn = 0, s_qs[0] = 0;
    if (in->mclick & 2) set_sel(p, &p->ent[i], !p->ent[i].sel);
    if (in->mdouble) {
        if (p->ent[i].attr & AM_DIR) cd(p, p->ent[i].name);
        else open_file(p, &p->ent[i]);
    }
}

/* ---------- viewer (F3) and quick view ---------- */

// The file is read through a window: any size opens at once. Text: UTF-8 is decoded (to code page
// 437 where it has the character), other bytes are shown as code page 437; tabs every 8 columns; CR LF
// and LF end lines. Hex: 8 bytes a row in 48 columns, 12 in 64. RASPMETAL: code page 850 (the grid's);
// 16 bytes a row from 80 columns, 32 from 137.
// hex: bytes a row, a multiple of 4 that fits ("%08X " + " %02X" and a character each): 8 or 12
static int hex_row(void)
{
    const int n = ((COLS - 9) / 4) & ~3;
    return n >= 32 ? 32 : n >= 16 ? 16 : n;
}
#define VROWS (ROWS - 2)                // rows 1..ROWS-2; the title above, the keys below
#define HEXN hex_row()

typedef struct {
    FIL *f;                             // NULL: a memory buffer (quick view)
    FSIZE_t size, top;                  // top: a row's first byte (text: a line start or a wrap point)
    uint8_t *win;
    FSIZE_t woff;
    UINT wlen, wcap;
    bool hex, wrap;
    int hscroll, width;                 // columns shown
    FSIZE_t found;                      // the last match (highlighted), flen 0 = none
    int flen;
    bool edit, etext, enib;             // RASPMETAL: hex editing (R11); the text column; the low nibble next
    FSIZE_t ecur;                       // the byte cursor
} view_t;

static view_t s_v;
static char s_vname[128], s_vpat[64], s_vmsg[48];
static int64_t s_vmsg_until;

// RASPMETAL: hex editing (R11, mcview's): the bytes changed, by offset, until F6 writes them into the
// file in place
typedef struct {
    FSIZE_t off;
    uint8_t b;
} hchg_t;
#define HCHG_MAX 65536
static hchg_t *s_hc;
static int s_nhc;
static char s_vpath[PATHLEN + 8];

static int hc_find(FSIZE_t off)                         // its index, or -(where it would go) - 1
{
    int lo = 0, hi = s_nhc - 1;
    while (lo <= hi) {
        const int m = (lo + hi) / 2;
        if (s_hc[m].off == off) return m;
        if (s_hc[m].off < off) lo = m + 1;
        else hi = m - 1;
    }
    return -lo - 1;
}

static int vbyte_file(view_t *v, FSIZE_t off);

static int vbyte(view_t *v, FSIZE_t off)                // the byte as shown: a change over the file's
{
    if (v == &s_v && s_nhc && off < v->size) {
        const int i = hc_find(off);
        if (i >= 0) return s_hc[i].b;
    }
    return vbyte_file(v, off);
}

static void hc_set(view_t *v, FSIZE_t off, uint8_t b)
{
    const int i = hc_find(off);
    if (b == vbyte_file(v, off)) {                      // back as the file has it: no change
        if (i >= 0) memmove(&s_hc[i], &s_hc[i + 1], (s_nhc-- - i - 1) * sizeof(hchg_t));
        return;
    }
    if (i >= 0) {
        s_hc[i].b = b;
        return;
    }
    if (s_nhc >= HCHG_MAX) return;
    const int at = -i - 1;
    memmove(&s_hc[at + 1], &s_hc[at], (s_nhc - at) * sizeof(hchg_t));
    s_hc[at] = (hchg_t){off, b};
    s_nhc++;
}

static int vbyte_file(view_t *v, FSIZE_t off)
{
    if (off >= v->size) return -1;
    if (off < v->woff || off >= v->woff + v->wlen) {
        if (!v->f) return -1;
        FSIZE_t start = (off > v->wcap / 4 ? off - v->wcap / 4 : 0) & ~(FSIZE_t)511;
        UINT br = 0;
        if (f_lseek(v->f, start) != FR_OK || read_any(v->f, v->win, v->wcap, &br) != FR_OK) br = 0;
        v->woff = start;
        v->wlen = br;
        if (off >= start + br) return -1;
    }
    return v->win[off - v->woff];
}

// A code point -> code page 850 (0x80-0xFF), or 0 (RASPMETAL: the ESP32's uni437, for 850)
static uint8_t uni850(uint32_t u)
{
    if (u >= 0x20 && u < 0x7F) return (uint8_t)u;
    for (int i = 0; i < 128; i++)
        if (fmp_cp850[i] == u) return (uint8_t)(0x80 + i);
    return 0;
}

// The character at off and its length in bytes: a byte, or 0x100 | a code page 437 glyph decoded from
// UTF-8; < 0 at the end
#define GLYPH 0x100
static int vchar(view_t *v, FSIZE_t off, int *len)
{
    int b = vbyte(v, off);
    *len = 1;
    if (b < 0x80) return b;
    int n = b >= 0xF0 && b <= 0xF4 ? 3 : b >= 0xE0 ? 2 : b >= 0xC2 ? 1 : 0;
    if (n) {
        uint32_t u = b & (0x3F >> n);
        int i = 1;
        for (; i <= n; i++) {
            int c = vbyte(v, off + i);
            if (c < 0 || (c & 0xC0) != 0x80) break;
            u = u << 6 | (c & 0x3F);
        }
        if (i > n) {
            *len = n + 1;
            uint8_t c = uni850(u);
            return GLYPH | (c ? c : '?');
        }
    }
    return b;                                           // not UTF-8: the byte, as code page 437
}

// One screen row from off, drawn at (x0, y) if y >= 0; returns where the next row starts
static FSIZE_t vrow(view_t *v, FSIZE_t off, int x0, int y)
{
    char cells[MAXCOLS + 1];
    uint8_t hl[MAXCOLS];
    int w = v->width, col = 0;
    memset(cells, ' ', w);
    memset(hl, 0, w);
    cells[w] = 0;
    while (off < v->size) {
        int len, c = vchar(v, off, &len);
        if (c < 0) break;
        if (c == '\n') {
            off += len;
            break;
        }
        if (c == '\r') {
            off += len;
            continue;
        }
        int cw = c == '\t' ? 8 - col % 8 : 1;
        if (v->wrap && col + cw > w && col) break;     // wraps here
        bool lit = v->flen && off >= v->found && off < v->found + v->flen;
        for (int k = 0; k < cw; k++, col++) {
            int x = col - (v->wrap ? 0 : v->hscroll);
            if (x >= 0 && x < w) {
                cells[x] = (char)(c & GLYPH ? c & 0xFF : c == '\t' ? ' ' : c < 0x20 || c == 0x7F ? '.' : c);
                hl[x] = lit;
            }
        }
        off += len;
        if (!v->wrap && col >= v->hscroll + w) {        // the rest of a long line is off screen
            int b;
            while ((b = vbyte(v, off)) >= 0) {
                off++;
                if (b == '\n') break;
            }
            break;
        }
    }
    if (y >= 0) {
        for (int x = 0; x < w;) {                       // runs of the same colour
            int e = x;
            while (e < w && hl[e] == hl[x]) e++;
            char t = cells[e];
            cells[e] = 0;
            put(x0 + x, y, cells + x, e - x, hl[x] ? K_BLACK : K_LGREY, hl[x] ? K_YELLOW : K_BLUE);
            cells[e] = t;
            x = e;
        }
    }
    return off;
}

static FSIZE_t line_start(view_t *v, FSIZE_t off)        // of the line holding off (at most 64 KB back)
{
    FSIZE_t lim = off > 65536 ? off - 65536 : 0;
    while (off > lim && vbyte(v, off - 1) != '\n') off--;
    return off;
}

static FSIZE_t prev_row(view_t *v, FSIZE_t top)
{
    if (v->hex) return top >= HEXN ? top - HEXN : 0;
    if (top == 0) return 0;
    FSIZE_t s = line_start(v, top);
    if (s == top) s = line_start(v, top - 1);
    if (!v->wrap) return s;
    FSIZE_t r = s, last = s;                            // the last wrapped row of that line before top
    while (r < top) {
        last = r;
        FSIZE_t n = vrow(v, r, 0, -1);
        if (n <= r) break;
        r = n;
    }
    return last;
}

static FSIZE_t next_row(view_t *v, FSIZE_t top)
{
    if (v->hex) return top + HEXN < v->size ? top + HEXN : top;
    FSIZE_t n = vrow(v, top, 0, -1);
    return n < v->size ? n : top;
}

static void vmsg(const char *m)
{
    strlcpy(s_vmsg, m, sizeof(s_vmsg));
    s_vmsg_until = fmp_us() + 3000000;
}

// The top bar: the file's name, then a message, or the mode, size and position
static void view_bar(const view_t *v)
{
    char t[MAXCOLS + 1], name[MAXCOLS + 1];
    int pct = v->size ? (int)((v->top * 100) / v->size) : 100;
    if (s_vmsg[0] && fmp_us() < s_vmsg_until) snprintf(t, sizeof(t), "%s ", s_vmsg);
    else if (v->edit) snprintf(t, sizeof(t), "hex edit%s %s %08llX/%llu B ", s_nhc ? " *" : "",
                               v->etext ? "text" : "hex", (unsigned long long)v->ecur, (unsigned long long)v->size);
    else snprintf(t, sizeof(t), "%s%s%s %llu B %3d%% ", v->hex ? "hex " : "", v->wrap ? "" : "nowrap ",
                  s_nhc ? "* " : "", (unsigned long long)v->size, pct);
    fit(name, s_vname, COLS - 2 - (int)strlen(t));
    char u[MAXCOLS + 2];
    snprintf(u, sizeof(u), " %s", name);
    put(0, 0, u, COLS, K_BLACK, K_CYAN);
    put(COLS - (int)strlen(t), 0, t, (int)strlen(t), K_BLACK, K_CYAN);
}

static void view_draw(void)
{
    view_t *v = &s_v;
    for (int y = 0; y < ROWS; y++) row_margin(y, y >= 1 && y <= VROWS ? K_BLUE : 0xFF);
    view_bar(v);
    FSIZE_t off = v->top;
    for (int r = 0; r < VROWS; r++) {
        if (!v->hex) {
            if (off < v->size || (r == 0 && v->size == 0)) off = vrow(v, off, 0, 1 + r);
            else put(0, 1 + r, "", COLS, K_LGREY, K_BLUE);
            continue;
        }
        if (off >= v->size) {
            put(0, 1 + r, "", COLS, K_LGREY, K_BLUE);
            continue;
        }
        char line[MAXCOLS + 1];
        int n = snprintf(line, sizeof(line), "%08llX ", (unsigned long long)off);
        put(0, 1 + r, line, n, K_YELLOW, K_BLUE);
        const int cx = 9 + HEXN * 3;                    // the characters' column
        for (int i = 0; i < HEXN; i++) {
            int b = vbyte(v, off + i), x = 9 + i * 3;
            bool lit = v->flen && off + i >= v->found && off + i < v->found + v->flen;
            int fg = lit ? K_BLACK : K_LGREY, bg = lit ? K_YELLOW : K_BLUE;
            if (b < 0) {
                put(x, 1 + r, "", 3, K_LGREY, K_BLUE);
                put(cx + i, 1 + r, "", 1, K_LGREY, K_BLUE);
                continue;
            }
            char hx[4];
            snprintf(hx, sizeof(hx), "%02X ", b);
            // RASPMETAL: hex editing (R11): changed bytes in yellow, the cursor in both columns (the
            // one typed into brighter)
            int hfg = fg, hbg = bg, tfg = fg, tbg = bg;
            if (!lit && s_nhc && hc_find(off + i) >= 0) hfg = tfg = K_YELLOW;
            if (v->edit && off + i == v->ecur) {
                hfg = tfg = K_BLACK;
                hbg = v->etext ? K_LGREY : K_CYAN;
                tbg = v->etext ? K_CYAN : K_LGREY;
            }
            put(x, 1 + r, hx, 2, hfg, hbg);
            put(x + 2, 1 + r, " ", 1, K_LGREY, K_BLUE);
            putc_(cx + i, 1 + r, b < 0x20 || b == 0x7F ? '.' : (uint8_t)b, tfg, tbg);
        }
        put(cx + HEXN, 1 + r, "", COLS - cx - HEXN, K_LGREY, K_BLUE);
        off += HEXN;
    }
    static const char *k[12] = {"Help", "", "Quit", "", "Goto", "", "Search", "", "", "Quit", "Mode", "Vid"};
    static const char *k4[12] = {"Help", "", "Quit", "", "Goto", "", "Srch", "", "", "Quit", "Mode", "Vid"};
    static const char *k3[12] = {"Hlp", "", "Qt", "", "Go", "", "Src", "", "", "Qt", "Mod", "Vid"};
    k[1] = v->wrap ? "UnWrap" : "Wrap";
    k4[1] = v->wrap ? "UnWr" : "Wrap";
    k3[1] = v->wrap ? "UnW" : "Wrp";
    k[3] = v->hex ? "Ascii" : "Hex";
    k4[3] = v->hex ? "Text" : "Hex";
    k3[3] = v->hex ? "Asc" : "Hex";
    if (v->hex) {                                       // RASPMETAL: hex editing (R11): F2 Edit, F6 Save
        k[1] = k4[1] = v->edit ? "View" : "Edit";
        k3[1] = v->edit ? "Vw" : "Ed";
    }
    k[5] = k4[5] = s_nhc ? "Save" : "";
    k3[5] = s_nhc ? "Sav" : "";
    draw_keybar(k, k4, k3);
}

// Show the row holding off near the top
static void view_show(view_t *v, FSIZE_t off)
{
    if (v->hex) {
        v->top = off - off % HEXN;
    } else {
        FSIZE_t r = line_start(v, off), n;
        while (v->wrap && (n = vrow(v, r, 0, -1)) <= off && n > r && n < v->size) r = n;
        v->top = r;
    }
    for (int i = 0; i < 3; i++) v->top = prev_row(v, v->top);    // a little context above
}

// A code point as UTF-8 into out (room for 3); returns the bytes written
static int utf8(uint32_t u, uint8_t *out)
{
    if (u < 0x80) return out[0] = (uint8_t)u, 1;
    if (u < 0x800) return out[0] = 0xC0 | u >> 6, out[1] = 0x80 | (u & 0x3F), 2;
    out[0] = 0xE0 | u >> 12, out[1] = 0x80 | ((u >> 6) & 0x3F), out[2] = 0x80 | (u & 0x3F);
    return 3;
}

// Typed text (code page 437, from a dialog) -> UTF-8, as the files are searched
static int to_utf8(const char *in, uint8_t *out, int max)
{
    int n = 0;
    for (const uint8_t *p = (const uint8_t *)in; *p && n <= max - 3; p++) {
        uint32_t u = *p >= 0x80 ? fmp_cp850[*p - 0x80] : *p;
        n += utf8(u, out + n);
    }
    return n;
}

static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

// A long pass over the file: every 200 ms the progress on the top bar, and Esc or B to stop it (true)
static bool scan_stop(const char *what, FSIZE_t done, FSIZE_t total, int64_t *next)
{
    if (fmp_us() < *next) return false;
    *next = fmp_us() + 200000;
    in_t in;
    read_in(&in);
    if (kp(&in, KEY_ESC) || (in.btn & B_B) || !s_on) return true;
    char m[48];
    snprintf(m, sizeof(m), "%s %d%%", what, total ? (int)(done * 100 / total) : 100);
    vmsg(m);
    view_bar(&s_v);
    grid_flush();
    return false;
}

// F7: text (case does not matter) or, in hex mode, hex bytes
static void view_search(bool again)
{
    view_t *v = &s_v;
    if (!again || !s_vpat[0]) {
        dlg_t d = {.title = "Search", .lines = {v->hex ? "Hex bytes, e.g. 4F 0A FF:" : "Text:"}, .nlines = 1,
                   .buttons = k_ok_cancel, .nbuttons = 2, .input = s_vpat, .input_len = sizeof(s_vpat)};
        if (dialog(&d) != 0 || !s_vpat[0]) return;
    }
    uint8_t needle[64];
    int n = 0;
    if (v->hex) {
        for (const char *p = s_vpat; *p && n < (int)sizeof(needle);) {
            while (*p == ' ') p++;
            if (hexval(p[0]) < 0 || hexval(p[1]) < 0) break;
            needle[n++] = (uint8_t)(hexval(p[0]) << 4 | hexval(p[1]));
            p += 2;
        }
    } else {
        n = to_utf8(s_vpat, needle, sizeof(needle));
    }
    if (!n) {
        vmsg("Nothing to search");
        return;
    }
    // Straight from the card in BOUNCE pieces, not through the window: the last n - 1 bytes of a
    // piece stay at the front of the next, so a match across two pieces is found too
    FSIZE_t from = v->flen ? v->found + 1 : v->top;
    FSIZE_t base = from, at = 0;                    // base: the file offset of s_bounce[0]
    UINT have = 0;
    bool found = false, stopped = false;
    int64_t next_draw = 0;
    const int64_t t0 = fmp_us();
    s_busy = true;
    if (f_lseek(v->f, from) == FR_OK) {
        for (;;) {
            if (scan_stop("Searching...", base, v->size, &next_draw)) {
                stopped = true;
                break;
            }
            UINT got = 0;
            if (f_lseek(v->f, base + have) != FR_OK || f_read(v->f, s_bounce + have, BOUNCE - have, &got) != FR_OK) break;
            have += got;
            for (UINT i = 0; i + n <= have && !found; i++) {
                int k = 0;
                for (; k < n; k++) {
                    const uint8_t b = s_bounce[i + k];
                    if (v->hex ? b != needle[k] : lower(b) != lower(needle[k])) break;
                }
                if (k == n) found = true, at = base + i;
            }
            if (found || got == 0 || have < (UINT)n) break;
            const UINT keep = n - 1;
            memmove(s_bounce, s_bounce + have - keep, keep);
            base += have - keep;
            have = keep;
        }
    }
    s_busy = false;
    const int64_t ms = (fmp_us() - t0) / 1000;
    FM_LOG("fm_search found=%d bytes=%llu ms=%lld%s", found, (unsigned long long)((found ? at : base + have) - from),
             (long long)ms, stopped ? " stopped" : "");
    if (found) {
        v->found = at;
        v->flen = n;
        view_show(v, at);
        vmsg("Found (n: next)");
    } else {
        v->flen = 0;
        vmsg(stopped ? "Search stopped" : "Not found");
    }
}

// F5: a line number (text) or offset (hex); 0x... an offset; ...% a percentage
static void view_goto(void)
{
    view_t *v = &s_v;
    char in[32] = "";
    dlg_t d = {.title = "Go to", .lines = {v->hex ? "Offset, 0x..., or 50%:" : "Line, offset 0x..., or 50%:"},
               .nlines = 1, .buttons = k_ok_cancel, .nbuttons = 2, .input = in, .input_len = sizeof(in)};
    if (dialog(&d) != 0 || !in[0]) return;
    char *end;
    unsigned long long x = strtoull(in, &end, 0);
    FSIZE_t off;
    if (*end == '%') {
        off = (FSIZE_t)((v->size * (x > 100 ? 100 : x)) / 100);
    } else if (v->hex || !strncmp(in, "0x", 2) || !strncmp(in, "0X", 2)) {
        off = (FSIZE_t)x;
    } else {                                            // line x, counted from the start (from the card)
        off = 0;
        unsigned long long line = 1;
        int64_t next_draw = 0;
        s_busy = true;
        if (f_lseek(v->f, 0) == FR_OK) {
            while (line < x && off < v->size) {
                UINT got = 0;
                if (scan_stop("Counting lines...", off, v->size, &next_draw)) break;
                if (f_lseek(v->f, off) != FR_OK || f_read(v->f, s_bounce, BOUNCE, &got) != FR_OK || !got) break;
                UINT i = 0;
                for (; i < got && line < x; i++) line += s_bounce[i] == '\n';
                off += i;
            }
        }
        s_busy = false;
    }
    if (off >= v->size) off = v->size ? v->size - 1 : 0;
    s_vmsg[0] = 0;
    v->flen = 0;
    if (v->hex) v->top = off - off % HEXN;
    else v->top = line_start(v, off);
}

// RASPMETAL: hex editing's save (R11): each changed byte written in place; the boot files' guard first;
// then the viewer's own handle opened again (its sector buffer held the old bytes)
static bool hex_save(view_t *v)
{
    bool asked = false;
    if (!guard(s_vpath, "Write into", &asked)) return false;
    FIL *f = ram(sizeof(FIL));
    FRESULT r = f ? f_open(f, s_vpath, FA_WRITE | FA_OPEN_EXISTING) : FR_NOT_ENOUGH_CORE;
    const bool opened = r == FR_OK;
    for (int i = 0; r == FR_OK && i < s_nhc; i++) {
        UINT bw = 0;
        r = f_lseek(f, s_hc[i].off);
        if (r == FR_OK) r = f_write(f, &s_hc[i].b, 1, &bw);
        if (r == FR_OK && bw != 1) r = FR_DENIED;
    }
    if (opened) {
        const FRESULT rc = f_close(f);
        if (r == FR_OK) r = rc;
    }
    free(f);
    if (r != FR_OK) {
        alert("Error", "Cannot save it:", fr_text(r));
        return false;
    }
    FM_LOG("fm_hexsave file=\"%s\" bytes=%d", s_vname, s_nhc);
    char m[48];
    snprintf(m, sizeof(m), "Saved, %d byte%s changed", s_nhc, s_nhc == 1 ? "" : "s");
    s_nhc = 0;
    f_close(v->f);
    f_open(v->f, s_vpath, FA_READ);
    v->wlen = 0;
    vmsg(m);
    return true;
}

// Leaving with changes not saved: Save, Discard or Cancel; true: leave
static bool hex_leave(view_t *v)
{
    if (!s_nhc) return true;
    static const char *const b[] = {"&Save", "&Discard", "&Cancel"};
    char l1[80];
    snprintf(l1, sizeof(l1), "%d byte%s changed. Save them?", s_nhc, s_nhc == 1 ? "" : "s");
    dlg_t d = {.title = "Hex edit", .lines = {l1}, .nlines = 1, .buttons = b, .nbuttons = 3};
    const int c = dialog(&d);
    if (c == 0) return hex_save(v);
    if (c == 1) {
        s_nhc = 0;
        return true;
    }
    return false;
}

// Enter on a file (RASPMETAL): an SD image opens as a folder (mc's archives), any other file in the viewer
static void open_file(panel_t *p, const ent_t *e)
{
    if (!image_name(e->name)) {
        view_file(p, e);
        return;
    }
    char ipath[PATHLEN];
    if (!join(ipath, sizeof(ipath), p->dir, e->name) || strlen(ipath) >= sizeof(p->dir) - 1) {
        message(K_LRED, "Path too long");
        return;
    }
    if (in_image(p->dir)) {
        message(K_LRED, "An image inside an image is not opened");
        return;
    }
    int k = -1;                                         // open already (the other panel's), else a free slot
    for (int i = 0; i < FMP_IMAGES && k < 0; i++)
        if (s_img[i][0] && !strcasecmp(s_img[i], ipath)) k = i;
    if (k < 0) {
        for (int i = 0; i < FMP_IMAGES && k < 0; i++)
            if (!s_img[i][0]) k = i;
        if (k < 0) {                                    // not met: a panel opens one only from the card
            message(K_LRED, "Two images at a time: %s and %s are open", base(s_img[0]), base(s_img[1]));
            return;
        }
        char fp[PATHLEN + 8], why[80];
        fpath(fp, sizeof(fp), p->dir, e->name);
        if (!fmp_image_open(k, fp, why, sizeof(why))) {
            alert("Not opened", e->name, why);
            return;
        }
        strlcpy(s_img[k], ipath, sizeof(s_img[k]));
        FM_LOG("fm_image enter \"%s\" slot %d", s_img[k], k);
    }
    cd(p, e->name);
    refresh_space();
}

static void view_file(panel_t *p, const ent_t *e)
{
    char path[PATHLEN + 8];
    fpath(path, sizeof(path), p->dir, e->name);
    FRESULT r = f_open(s_in, path, FA_READ);
    if (r != FR_OK) {
        alert("Error", "Cannot open the file:", fr_text(r));
        return;
    }
    view_t *v = &s_v;
    v->win = big(s_vwin);
    s_hc = big(HCHG_MAX * sizeof(hchg_t));              // RASPMETAL: hex editing's changes (R11)
    s_nhc = 0;
    if (!v->win || !s_hc) {
        f_close(s_in);
        free(v->win);
        free(s_hc);
        v->win = NULL;
        s_hc = NULL;
        alert("Error", "Out of memory", NULL);
        return;
    }
    strlcpy(s_vpath, path, sizeof(s_vpath));
    v->f = s_in;
    v->size = f_size(s_in);
    v->top = 0;
    v->woff = 0;
    v->wlen = 0;
    v->wcap = s_vwin;
    v->flen = 0;
    v->hscroll = 0;
    v->width = COLS;
    v->wrap = true;
    v->edit = v->etext = v->enib = false;
    v->ecur = 0;
    // binary files open in hex: a NUL in the first 512 bytes
    v->hex = false;
    for (FSIZE_t i = 0; i < 512 && i < v->size && !v->hex; i++) v->hex = vbyte(v, i) == 0;
    strlcpy(s_vname, e->name, sizeof(s_vname));
    s_vmsg[0] = 0;
    s_bg = view_draw;
    flush_input();
    FM_LOG("fm_view file=\"%s\" bytes=%llu hex=%d", e->name, (unsigned long long)v->size, v->hex);
    for (;;) {
        view_draw();
        present();
        in_t in;
        read_in(&in);
        if (!s_on) break;
        if (v->edit && in.mouse && (in.mclick & 1) && in.my >= 1 && in.my <= VROWS) {   // R9: a byte clicked
            const int cx = 9 + HEXN * 3;
            int i = -1;
            if (in.mx >= 9 && in.mx < 9 + HEXN * 3) i = (in.mx - 9) / 3, v->etext = false;
            else if (in.mx >= cx && in.mx < cx + HEXN) i = in.mx - cx, v->etext = true;
            const FSIZE_t at = v->top + (FSIZE_t)(in.my - 1) * HEXN + (FSIZE_t)(i < 0 ? 0 : i);
            if (i >= 0 && at < v->size) v->ecur = at, v->enib = false;
        }
        if (v->edit) {
            // RASPMETAL: hex editing (R11): the moves move the byte cursor, the rows follow it
            const FSIZE_t last = v->size ? v->size - 1 : 0, page = (FSIZE_t)HEXN * (VROWS - 1);
            FSIZE_t c = v->ecur;
            const FSIZE_t was = c;
            if (rep(&in, KEY_LEFT, B_LEFT)) c = c ? c - 1 : 0;
            if (rep(&in, KEY_RIGHT, B_RIGHT)) c = c < last ? c + 1 : last;
            if (rep(&in, KEY_UP, B_UP)) c = c >= (FSIZE_t)HEXN ? c - HEXN : c;
            if (rep(&in, KEY_DOWN, B_DOWN)) c = c + HEXN <= last ? c + HEXN : c;
            if (rep(&in, KEY_PGUP, B_LB)) c = c >= page ? c - page : c % HEXN;
            if (rep(&in, KEY_PGDN, B_RB)) c = c + page <= last ? c + page : last;
            if (kp(&in, KEY_HOME)) c = in.ctrl ? 0 : c - c % HEXN;
            if (kp(&in, KEY_END)) c = in.ctrl ? last : (c - c % HEXN + HEXN - 1 <= last ? c - c % HEXN + HEXN - 1 : last);
            if (c != was) v->enib = false;
            v->ecur = c;
        } else {
            if (rep(&in, KEY_UP, B_UP)) v->top = prev_row(v, v->top);
            if (rep(&in, KEY_DOWN, B_DOWN)) v->top = next_row(v, v->top);
            if (rep(&in, KEY_PGUP, B_LB))
                for (int i = 0; i < VROWS - 1; i++) v->top = prev_row(v, v->top);
            if (rep(&in, KEY_PGDN, B_RB) || kp(&in, KEY_SPACE))
                for (int i = 0; i < VROWS - 1; i++) v->top = next_row(v, v->top);
            if (rep(&in, KEY_LEFT, B_LEFT) && !v->wrap && v->hscroll > 0) v->hscroll -= 8;
            if (rep(&in, KEY_RIGHT, B_RIGHT) && !v->wrap) v->hscroll += 8;
            if (kp(&in, KEY_HOME)) v->top = 0, v->hscroll = 0;
            if (kp(&in, KEY_END)) {
                v->top = v->hex ? (v->size ? (v->size - 1) - (v->size - 1) % HEXN : 0) : line_start(v, v->size);
                for (int i = 0; i < VROWS - 1; i++) v->top = prev_row(v, v->top);
            }
        }
        if (kp(&in, KEY_F(1))) {
            static const char *const t[] = {
                "Up/Down, PgUp/PgDn, Space, Home/End",
                "  move (pad: d-pad, L1 / R1)",
                "Left / Right   sideways, unwrapped",
                "F2 wrap (X)   F4 hex / text (A)",
                "F5 go to a line, offset or percent",
                "F7 search (text, or hex)   n next",
                "In hex: F2 edit; Tab hex / text,",
                "  digits or letters; F6 save",
                "F3, F10, Esc (B)   back to the panels",
                "F11 mode           F12 video mode",
            };
            show_text("Viewer", t, sizeof(t) / sizeof(t[0]));
        }
        if (kp(&in, KEY_F(2)) || (in.btn & B_X)) {
            if (v->hex) {                               // RASPMETAL: mcview's hex edit mode (R11)
                v->edit = !v->edit;
                v->enib = false;
                if (v->edit && (v->ecur < v->top || v->ecur >= v->top + (FSIZE_t)HEXN * VROWS)) v->ecur = v->top;
                if (v->ecur >= v->size) v->ecur = v->size ? v->size - 1 : 0;
                if (!v->size) v->edit = false;
            } else {
                v->wrap = !v->wrap;
                v->hscroll = 0;
                v->top = line_start(v, v->top);         // a wrapped row may start mid-line
            }
        }
        if ((kp(&in, KEY_F(4)) || (in.btn & B_A)) && !v->edit) {
            v->hex = !v->hex;
            v->top = v->hex ? v->top - v->top % HEXN : line_start(v, v->top);
        }
        if (kp(&in, KEY_F(5))) view_goto();
        if (kp(&in, KEY_F(6)) && s_nhc) hex_save(v);
        if (kp(&in, KEY_F(7))) view_search(false);
        bool quit = kp(&in, KEY_F(3)) || kp(&in, KEY_F(10)) || (in.btn & B_B);
        int c;
        while ((c = getch()) >= 0) {
            if (in.ctrl || in.alt) continue;
            if (c == 27) quit = true;
            else if (v->edit && c == '\t') v->etext = !v->etext, v->enib = false;
            else if (v->edit && !v->etext && hexval(c) >= 0) {        // a nibble: the high, then the low
                const int b = vbyte(v, v->ecur), h = hexval(c);
                hc_set(v, v->ecur, (uint8_t)(v->enib ? (b & 0xF0) | h : (b & 0x0F) | h << 4));
                if (v->enib && v->ecur + 1 < v->size) v->ecur++;
                v->enib = !v->enib;
            } else if (v->edit && v->etext && c >= 0x20 && c != 0x7F) {  // a character: the byte
                const uint8_t b = to437(c);
                if (b) {
                    hc_set(v, v->ecur, b);
                    if (v->ecur + 1 < v->size) v->ecur++;
                }
            } else if (!v->edit && c == 'q') quit = true;
            else if (!v->edit && c == 'n') view_search(true);
        }
        if (v->edit) {                                  // the cursor's row in sight
            const FSIZE_t row = v->ecur - v->ecur % HEXN;
            if (row < v->top) v->top = row;
            if (row >= v->top + (FSIZE_t)HEXN * VROWS) v->top = row - (FSIZE_t)HEXN * (VROWS - 1);
        }
        if (quit && hex_leave(v)) break;
    }
    f_close(s_in);
    free(v->win);
    free(s_hc);
    v->win = NULL;
    s_hc = NULL;
    s_nhc = 0;
    v->f = NULL;
    v->edit = false;
    s_bg = draw_all;
    flush_input();
}

// Ctrl-Q: the other panel shows the start of the file under the cursor
#define QV_BYTES 2048
static struct {
    char key[PATHLEN + 260];
    uint8_t *buf;
    UINT len;
    bool err;
} s_qv;

static void draw_quick(int x0, panel_t *p)
{
    frame(x0, "Quick view", false);
    for (int y = 1; y < R_SEP; y++) put(x0 + 1, y, "", PW - 2, K_LGREY, K_BLUE);
    put(x0 + 1, R_STAT, "", PW - 2, K_LGREY, K_BLUE);
    if (!p->n) return;
    const ent_t *e = &p->ent[p->cur];
    if (e->attr & AM_DIR) {
        put(x0 + 2, 2, strcmp(e->name, "..") ? "A folder" : "The folder above", PW - 4, K_LGREY, K_BLUE);
        return;
    }
    char key[sizeof(s_qv.key)];
    snprintf(key, sizeof(key), "%s/%s", p->dir, e->name);
    if (strcmp(key, s_qv.key)) {                        // the file's start, read once
        strlcpy(s_qv.key, key, sizeof(s_qv.key));
        if (!s_qv.buf) s_qv.buf = malloc(QV_BYTES);
        char path[PATHLEN + 8];
        fpath(path, sizeof(path), p->dir, e->name);
        s_qv.len = 0;
        s_qv.err = !s_qv.buf || f_open(s_in, path, FA_READ) != FR_OK;
        if (!s_qv.err) {
            f_read(s_in, s_qv.buf, QV_BYTES, &s_qv.len);
            f_close(s_in);
        }
    }
    if (s_qv.err) {
        put(x0 + 2, 2, "Cannot read it", PW - 4, K_LRED, K_BLUE);
        return;
    }
    view_t q = {.size = s_qv.len, .win = s_qv.buf, .wlen = s_qv.len, .wcap = s_qv.len, .wrap = true, .width = PW - 2};
    for (UINT i = 0; i < s_qv.len && i < 512 && !q.hex; i++) q.hex = s_qv.buf[i] == 0;
    const int nb = (PW - 2 - 5) / 4;                    // hex: bytes a line ("%04X" + " %02X" and a character each)
    FSIZE_t off = 0;
    for (int y = 1; y < R_SEP && off < q.size; y++) {
        if (!q.hex) {
            off = vrow(&q, off, x0 + 1, y);
            continue;
        }
        char line[MAXCOLS + 1];
        int n = snprintf(line, sizeof(line), "%04X", (unsigned)off);
        for (int i = 0; i < nb && off + i < q.size; i++) n += snprintf(line + n, sizeof(line) - n, " %02X", s_qv.buf[off + i]);
        put(x0 + 1, y, line, 4 + 3 * nb, K_LGREY, K_BLUE);
        for (int i = 0; i < nb && off + i < q.size; i++) {
            uint8_t b = s_qv.buf[off + i];
            putc_(x0 + 1 + 5 + 3 * nb + i, y, b < 0x20 || b == 0x7F ? '.' : b, K_LGREY, K_BLUE);
        }
        off += nb;
    }
}

/* ---------- the editor (F4, Shift-F4) ---------- */

// After mcedit, as the P4's batch 4. The text is a gap buffer in PSRAM (files up to s_ed_max: 2 MB
// with PSRAM, 16 KB without); bytes as in the file, UTF-8 shown as in the viewer, typed characters
// inserted as UTF-8. Line ends are kept (LF, or CR LF when the file uses them); Tab gives 4 spaces,
// or a tab in files that already have tabs. Saving writes "<name>.new", then replaces the file.
#define ED_ROWS (ROWS - 2)                  // rows 1..ROWS-2; the bar above, the keys below

typedef struct {
    uint8_t *b;
    size_t cap, gs, ge;                 // the text: b[0, gs) then b[ge, cap)
} gbuf_t;

typedef struct {
    uint8_t type;                       // 1 inserted, 2 deleted
    bool chain;                         // undone together with the record before it
    uint32_t pos, len, data;            // data: offset of the deleted bytes in the undo buffer
    int64_t t;
} undo_t;

typedef struct {
    gbuf_t g;
    size_t cur, top, anchor;            // cursor; first row's line start; the selection's other end
    size_t mend;                        // a finished F3 block's end (while marking, the cursor is)
    bool sel, persist, marking;         // persist: made with F3 (stays while the cursor moves)
    int hscroll, want;                  // first column shown; the column Up / Down aim for
    long line, lines;                   // the cursor's line (from 1); lines in the file
    bool modified, ovr, crlf, tabs;
    char dir[PATHLEN], name[256];
    undo_t *undo;
    int nundo, saved;                   // saved: nundo when last saved (-1: unknown)
    uint8_t *ubuf;
    size_t uused;
    char pat[64], with[64], msg[64];
    int64_t msg_until;
} ed_t;

static ed_t s_e;
static uint8_t *s_clip;
static size_t s_cliplen;
static size_t s_ed_max, s_undo_bytes;   // by PSRAM (fm_main)
static int s_undo_recs;

static void *bigm(size_t n)
{
    return malloc(n);                                   // RASPMETAL: one kind of memory
}

// f_write() from any memory: from PSRAM through the internal buffer, as read_any() (RASPMETAL:
// straight, in BOUNCE pieces)
static FRESULT write_any(FIL *f, const uint8_t *src, size_t n)
{
    while (n) {
        const UINT want = n < BOUNCE ? n : BOUNCE;
        const uint8_t *p = src;
        UINT bw = 0;
        FRESULT r = f_write(f, p, want, &bw);
        if (r != FR_OK) return r;
        if (bw < want) return FR_DENIED;                // the card is full
        src += want, n -= want;
    }
    return FR_OK;
}

static size_t gb_len(const gbuf_t *g) { return g->cap - (g->ge - g->gs); }

static int gb_at(const gbuf_t *g, size_t i)
{
    if (i >= gb_len(g)) return -1;
    return g->b[i < g->gs ? i : i + (g->ge - g->gs)];
}

static void gb_move(gbuf_t *g, size_t pos)
{
    if (pos < g->gs) {
        size_t n = g->gs - pos;
        memmove(g->b + g->ge - n, g->b + pos, n);
        g->gs -= n, g->ge -= n;
    } else if (pos > g->gs) {
        size_t n = pos - g->gs;
        memmove(g->b + g->gs, g->b + g->ge, n);
        g->gs += n, g->ge += n;
    }
}

static bool gb_insert(gbuf_t *g, size_t pos, const uint8_t *s, size_t n)
{
    if (g->ge - g->gs < n) {                            // grow
        size_t need = gb_len(g) + n, cap = need + need / 2 + 65536, tail = g->cap - g->ge;
        uint8_t *b = bigm(cap);
        if (!b) return false;
        memcpy(b, g->b, g->gs);
        memcpy(b + cap - tail, g->b + g->ge, tail);
        free(g->b);
        g->b = b, g->ge = cap - tail, g->cap = cap;
    }
    gb_move(g, pos);
    memcpy(g->b + g->gs, s, n);
    g->gs += n;
    return true;
}

static void gb_copy(const gbuf_t *g, size_t pos, size_t n, uint8_t *out)
{
    for (size_t i = 0; i < n; i++) out[i] = (uint8_t)gb_at(g, pos + i);
}

static long count_nl(const gbuf_t *g, size_t a, size_t b)
{
    long n = 0;
    for (size_t i = a; i < b; i++) n += gb_at(g, i) == '\n';
    return n;
}

static size_t e_lstart(size_t p)
{
    while (p > 0 && gb_at(&s_e.g, p - 1) != '\n') p--;
    return p;
}

static size_t e_lend(size_t p)                          // before the line's CR LF / LF, or the end
{
    size_t n = gb_len(&s_e.g);
    while (p < n && gb_at(&s_e.g, p) != '\n') p++;
    if (p > 0 && gb_at(&s_e.g, p - 1) == '\r' && (p == n || gb_at(&s_e.g, p) == '\n')) p--;
    return p;
}

static bool cont(int b) { return b >= 0x80 && b < 0xC0; }

static size_t e_next(size_t p)
{
    size_t n = gb_len(&s_e.g);
    if (p >= n) return n;
    if (gb_at(&s_e.g, p) == '\r' && gb_at(&s_e.g, p + 1) == '\n') return p + 2;
    for (p++; p < n && cont(gb_at(&s_e.g, p)); p++) {}
    return p;
}

static size_t e_prev(size_t p)
{
    if (p == 0) return 0;
    p--;
    if (gb_at(&s_e.g, p) == '\n' && p > 0 && gb_at(&s_e.g, p - 1) == '\r') return p - 1;
    while (p > 0 && cont(gb_at(&s_e.g, p))) p--;
    return p;
}

static int e_w(int b, int col) { return b == '\t' ? 8 - col % 8 : b == '\r' || cont(b) ? 0 : 1; }

static int e_col(size_t p)
{
    int col = 0;
    for (size_t i = e_lstart(p); i < p; i++) col += e_w(gb_at(&s_e.g, i), col);
    return col;
}

static size_t e_atcol(size_t ls, int want)              // the position on ls's line nearest column want
{
    size_t p = ls, end = e_lend(ls);
    int col = 0;
    while (p < end) {
        int w = e_w(gb_at(&s_e.g, p), col);
        if (col + w > want && w) break;
        col += w;
        p = e_next(p);
    }
    return p;
}

static void e_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_e.msg, sizeof(s_e.msg), fmt, ap);
    va_end(ap);
    s_e.msg_until = fmp_us() + 3000000;
}

// Cursor moves keep the line number; a selection made with Shift follows, one made with F3 stays
static void e_goto(size_t np, bool shift)
{
    ed_t *e = &s_e;
    if (shift && !e->sel) e->sel = true, e->persist = false, e->anchor = e->cur;
    else if (!shift && !e->marking && e->sel && !e->persist) e->sel = false;
    if (np > e->cur) e->line += count_nl(&e->g, e->cur, np);
    else e->line -= count_nl(&e->g, np, e->cur);
    e->cur = np;
}

static void undo_room(size_t bytes)
{
    ed_t *e = &s_e;
    if (e->nundo < s_undo_recs && e->uused + bytes <= s_undo_bytes) return;
    int drop = e->nundo / 4 + 1;                        // the oldest quarter goes
    if (drop > e->nundo) drop = e->nundo;
    size_t cut = drop < e->nundo ? e->undo[drop].data : e->uused;
    memmove(e->ubuf, e->ubuf + cut, e->uused - cut);
    e->uused -= cut;
    memmove(e->undo, e->undo + drop, (e->nundo - drop) * sizeof(undo_t));
    e->nundo -= drop;
    for (int i = 0; i < e->nundo; i++) e->undo[i].data -= cut;
    e->saved = e->saved >= drop ? e->saved - drop : -1;
    if (bytes > s_undo_bytes) e->nundo = 0, e->uused = 0;
}

// Insert / delete at pos, keeping the cursor, its line and the line count right; recorded for undo
static bool e_ins(size_t pos, const uint8_t *s, size_t n, bool record)
{
    ed_t *e = &s_e;
    if (!n) return true;
    if (!gb_insert(&e->g, pos, s, n)) {
        e_msg("Out of memory");
        return false;
    }
    long nl = 0;
    for (size_t i = 0; i < n; i++) nl += s[i] == '\n';
    e->lines += nl;
    if (pos <= e->cur) e->cur += n, e->line += nl;
    if (e->sel && pos <= e->anchor) e->anchor += n;
    if (e->sel && pos < e->mend) e->mend += n;
    if (pos < e->top) e->top += n;
    e->modified = true;
    if (record) {
        undo_t *u = e->nundo ? &e->undo[e->nundo - 1] : NULL;
        int64_t now = fmp_us();
        // typing joins the previous typing (one undo step) until a new line, a pause of 2 s or a save
        bool join = u && u->type == 1 && u->pos + u->len == pos && now - u->t < 2000000 && !nl && n == 1 &&
                    e->saved != e->nundo && gb_at(&e->g, pos - 1) != '\n';
        if (join) {
            u->len += n, u->t = now;
        } else {
            undo_room(0);
            e->undo[e->nundo++] = (undo_t){.type = 1, .pos = pos, .len = n, .t = now};
        }
    }
    return true;
}

static void e_del(size_t pos, size_t n, bool record)
{
    ed_t *e = &s_e;
    if (!n) return;
    if (record) {
        undo_room(n);
        if (n <= s_undo_bytes) {
            gb_copy(&e->g, pos, n, e->ubuf + e->uused);
            e->undo[e->nundo++] = (undo_t){.type = 2, .pos = pos, .len = n, .data = e->uused, .t = fmp_us()};
            e->uused += n;
        }
    }
    long nl = count_nl(&e->g, pos, pos + n);
    if (pos + n <= e->cur) e->cur -= n, e->line -= nl;
    else if (pos < e->cur) e->line -= count_nl(&e->g, pos, e->cur), e->cur = pos;
    if (e->sel) e->anchor = e->anchor >= pos + n ? e->anchor - n : e->anchor > pos ? pos : e->anchor;
    if (e->sel) e->mend = e->mend >= pos + n ? e->mend - n : e->mend > pos ? pos : e->mend;
    gb_move(&e->g, pos);
    e->g.ge += n;
    e->lines -= nl;
    if (e->top > pos) e->top = e_lstart(e->top > pos + n ? e->top - n : pos);
    e->modified = true;
}

static void sel_range(size_t *a, size_t *b)
{
    ed_t *e = &s_e;
    size_t o = e->persist && !e->marking ? e->mend : e->cur;
    *a = e->anchor < o ? e->anchor : o;
    *b = e->anchor < o ? o : e->anchor;
}

// F3: start a block at the cursor; again: its end is the cursor, and it stays while the cursor moves
static void e_mark(void)
{
    ed_t *e = &s_e;
    if (!e->marking) e->sel = e->persist = e->marking = true, e->anchor = e->mend = e->cur;
    else e->marking = false, e->mend = e->cur;
}

static bool sel_delete(void)
{
    ed_t *e = &s_e;
    size_t a, b;
    if (!e->sel) return false;
    sel_range(&a, &b);
    e->sel = e->marking = false;
    e_del(a, b - a, true);
    return true;
}

static void clip_set(size_t a, size_t b)
{
    free(s_clip);
    s_cliplen = b - a;
    s_clip = bigm(s_cliplen ? s_cliplen : 1);
    if (!s_clip) {
        s_cliplen = 0;
        return;
    }
    gb_copy(&s_e.g, a, s_cliplen, s_clip);
}

// The records made since `from` (e->nundo then) are one step: a replacement, a block moved, typing
// over a selection or in overwrite mode
static void undo_chain(int from)
{
    ed_t *e = &s_e;
    for (int i = from + 1; i < e->nundo && from >= 0; i++) e->undo[i].chain = true;
}

static void e_undo(void)
{
    ed_t *e = &s_e;
    if (!e->nundo) {
        e_msg("Nothing to undo");
        return;
    }
    e->sel = e->marking = false;
    for (;;) {
        undo_t u = e->undo[--e->nundo];
        if (u.type == 1) {
            e_goto(u.pos + u.len, false);
            e_del(u.pos, u.len, false);
        } else {
            e_goto(u.pos, false);
            e_ins(u.pos, e->ubuf + u.data, u.len, false);
            e->uused = u.data;
        }
        if (!u.chain || !e->nundo) break;
    }
    e->modified = e->nundo != e->saved;
}

// Typed text at the cursor: a selection made with Shift is replaced; overwrite mode replaces a char
static void e_type(const uint8_t *s, size_t n)
{
    ed_t *e = &s_e;
    const int u0 = e->nundo;
    bool replaced = false;
    if (e->sel && !e->persist) replaced = sel_delete();
    if (e->ovr && s[0] != '\n' && s[0] != '\r') {
        size_t end = e_lend(e->cur);
        if (e->cur < end) e_del(e->cur, e_next(e->cur) - e->cur, true), replaced = true;
    }
    e_ins(e->cur, s, n, true);
    if (replaced) undo_chain(u0);
}

static void e_newline(void)
{
    ed_t *e = &s_e;
    uint8_t t[130];
    size_t n = 0;
    if (e->crlf) t[n++] = '\r';
    t[n++] = '\n';
    for (size_t p = e_lstart(e->cur); p < e->cur && n < sizeof(t); p++) {   // the line's indent
        int b = gb_at(&e->g, p);
        if (b != ' ' && b != '\t') break;
        t[n++] = (uint8_t)b;
    }
    const int u0 = e->nundo;
    const bool replaced = e->sel && !e->persist && sel_delete();
    e_ins(e->cur, t, n, true);
    if (replaced) undo_chain(u0);
}

static void e_scroll(void)
{
    ed_t *e = &s_e;
    size_t ls = e_lstart(e->cur);
    if (ls < e->top) {
        e->top = ls;
    } else {
        long n = 0;
        size_t p = e->top;
        for (; p < ls && n < ED_ROWS; p++) n += gb_at(&e->g, p) == '\n';
        if (n >= ED_ROWS) {                             // far below: the cursor's line near the bottom
            e->top = ls;
            for (int i = 0; i < ED_ROWS - 1 && e->top > 0; i++) e->top = e_lstart(e->top - 1);
        }
    }
    int col = e_col(e->cur);
    if (col < e->hscroll) e->hscroll = col / 8 * 8;
    if (col >= e->hscroll + COLS) e->hscroll = (col - COLS + 16) / 8 * 8;
}

static void ed_draw(void)
{
    ed_t *e = &s_e;
    for (int y = 0; y < ROWS; y++) row_margin(y, y >= 1 && y <= ED_ROWS ? K_BLUE : 0xFF);
    char t[MAXCOLS + 8], st[MAXCOLS + 8], nm[MAXCOLS + 1];
    if (e->msg[0] && fmp_us() < e->msg_until) snprintf(st, sizeof(st), "%s ", e->msg);
    else snprintf(st, sizeof(st), "%s L:%ld/%ld C:%d %s ", e->marking ? "MARK" : "", e->line, e->lines,
                  e_col(e->cur) + 1, e->ovr ? "OVR" : "INS");
    fit(nm, e->name, COLS - 4 - (int)strlen(st));
    snprintf(t, sizeof(t), " %s%s", nm, e->modified ? " *" : "");
    put(0, 0, t, COLS, K_BLACK, K_CYAN);
    put(COLS - (int)strlen(st), 0, st, (int)strlen(st), K_BLACK, K_CYAN);
    size_t a = 0, b = 0, n = gb_len(&e->g), off = e->top;
    if (e->sel) sel_range(&a, &b);
    for (int r = 0; r < ED_ROWS; r++) {
        char cells[MAXCOLS + 1];
        uint8_t att[MAXCOLS];                           // 0 text, 1 selected, 2 cursor
        memset(cells, ' ', COLS);
        memset(att, 0, COLS);
        cells[COLS] = 0;
        int col = 0;
        bool row_used = off < n || (off == n && (r == 0 || gb_at(&e->g, n - 1) == '\n'));
        while (row_used) {
            int c = gb_at(&e->g, off), len = 1;
            bool at_cur = off == e->cur, lit = off >= a && off < b;
            if (c < 0 || c == '\n' || (c == '\r' && gb_at(&e->g, off + 1) == '\n')) {
                int x = col - e->hscroll;
                if (at_cur && x >= 0 && x < COLS) att[x] = 2;
                if (lit && x >= 0 && x < COLS && c >= 0) att[x] = att[x] ? att[x] : 1;
                if (c == '\r') off++;
                if (c >= 0) off++;
                else off = n + 1;
                break;
            }
            int g = c;
            if (c >= 0x80) {                            // UTF-8, as the viewer decodes it
                int k = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 ? 1 : 0;
                uint32_t u = c & (0x3F >> k);
                int i = 1;
                for (; k && i <= k; i++) {
                    int d = gb_at(&e->g, off + i);
                    if (d < 0 || !cont(d)) break;
                    u = u << 6 | (d & 0x3F);
                }
                if (k && i > k) {
                    len = k + 1;
                    g = uni850(u);
                    if (!g) g = '?';
                }
            } else if (c < 0x20 && c != '\t') {
                g = '.';
            }
            int w = c == '\t' ? 8 - col % 8 : 1;
            for (int k = 0; k < w; k++, col++) {
                int x = col - e->hscroll;
                if (x < 0 || x >= COLS) continue;
                cells[x] = (char)(c == '\t' ? ' ' : g);
                att[x] = at_cur && k == 0 ? 2 : lit ? 1 : 0;
            }
            off += len;
        }
        for (int x = 0; x < COLS;) {
            int y = x;
            while (y < COLS && att[y] == att[x]) y++;
            char keep = cells[y];
            cells[y] = 0;
            static const uint8_t fg[3] = {K_LGREY, K_BLACK, K_BLACK};
            uint8_t bg = att[x] == 2 ? (e->ovr ? K_YELLOW : K_LGREY) : att[x] == 1 ? K_CYAN : K_BLUE;
            put(x, 1 + r, cells + x, y - x, fg[att[x]], bg);
            cells[y] = keep;
            x = y;
        }
    }
    static const char *const k[12] = {"Help", "Save", "Mark", "Replac", "Copy", "Move", "Search", "Delete", "Menu",
                                      "Quit", "Mode", "Vid"};
    static const char *const k4[12] = {"Help", "Save", "Mark", "Repl", "Copy", "Move", "Srch", "Del", "Menu", "Quit",
                                       "Mode", "Vid"};
    static const char *const k3[12] = {"Hlp", "Sav", "Mrk", "Rpl", "Cpy", "Mov", "Src", "Del", "Mnu", "Qt", "Mod",
                                       "Vid"};
    draw_keybar(k, k4, k3);
}

static bool s_e_boot_ok;                // RASPMETAL: a boot file's second yes, once an edit

static bool e_save(void)
{
    ed_t *e = &s_e;
    const int64_t t0 = fmp_us();
    char path[PATHLEN + 280], tmp[PATHLEN + 290];
    fpath(path, sizeof(path), e->dir, e->name);
    if (!guard(path, "Save", &s_e_boot_ok)) return false;
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    FIL *f = s_out ? s_out : ram(sizeof(FIL));          // s_out is a copy's: there is none now
    FRESULT r = f ? f_open(f, tmp, FA_WRITE | FA_CREATE_ALWAYS) : FR_NOT_ENOUGH_CORE;
    if (r == FR_OK) {                                   // the text before the gap, then after it
        r = write_any(f, e->g.b, e->g.gs);
        if (r == FR_OK) r = write_any(f, e->g.b + e->g.ge, e->g.cap - e->g.ge);
        FRESULT rc = f_close(f);
        if (r == FR_OK) r = rc;
    }
    if (f != s_out) free(f);
    if (r == FR_OK) {
        FRESULT u = f_unlink(path);
        if (u != FR_OK && u != FR_NO_FILE) r = u;
    }
    if (r == FR_OK) r = f_rename(tmp, path);
    if (r != FR_OK) {
        f_unlink(tmp);
        alert("Error", "Cannot save it:", fr_text(r));
        return false;
    }
    e->modified = false;
    e->saved = e->nundo;
    e_msg("Saved, %lu bytes", (unsigned long)gb_len(&e->g));
    FM_LOG("fm_save file=\"%s\" bytes=%lu ms=%lld", e->name, (unsigned long)gb_len(&e->g),
             (long long)((fmp_us() - t0) / 1000));
    return true;
}

static void e_save_as(void)
{
    ed_t *e = &s_e;
    char in[PATHLEN];
    shown(in, sizeof(in), e->dir);
    strlcat(in, "/", sizeof(in));
    strlcat(in, e->name, sizeof(in));
    dlg_t d = {.title = "Save as", .lines = {"Save the file as:"}, .nlines = 1, .buttons = k_ok_cancel, .nbuttons = 2,
               .input = in, .input_len = sizeof(in)};
    if (dialog(&d) != 0 || !in[0]) return;
    char rel[PATHLEN];
    if (!norm(e->dir, in, rel, sizeof(rel)) || !strcmp(rel, "/")) return;
    char *sl = strrchr(rel, '/');
    strlcpy(e->name, sl + 1, sizeof(e->name));
    if (sl == rel) strcpy(e->dir, "/");
    else *sl = 0, strlcpy(e->dir, rel, sizeof(e->dir));
    e_save();
}

static bool e_find(const char *pat, size_t from, bool wrap, size_t *at, size_t *len)
{
    uint8_t nd[64];
    int n = to_utf8(pat, nd, sizeof(nd));
    size_t total = gb_len(&s_e.g);
    if (!n) return false;
    for (int pass = 0; pass < (wrap ? 2 : 1); pass++) {
        size_t start = pass ? 0 : from, stop = pass ? from : total;
        for (size_t p = start; p + n <= total && p < stop + (pass ? n : 0); p++) {
            int i = 0;
            while (i < n && lower(gb_at(&s_e.g, p + i)) == lower(nd[i])) i++;
            if (i == n) {
                *at = p, *len = (size_t)n;
                if (pass) e_msg("From the top");
                return true;
            }
        }
    }
    return false;
}

static void e_search(bool again)
{
    ed_t *e = &s_e;
    if (!again || !e->pat[0]) {
        dlg_t d = {.title = "Search", .lines = {"Text (case does not matter):"}, .nlines = 1, .buttons = k_ok_cancel,
                   .nbuttons = 2, .input = e->pat, .input_len = sizeof(e->pat)};
        if (dialog(&d) != 0 || !e->pat[0]) return;
    }
    size_t at, n;
    if (!e_find(e->pat, e->sel ? e->cur : e->cur + (again ? 1 : 0), true, &at, &n)) {
        e_msg("Not found");
        return;
    }
    e->sel = e->marking = false;
    e_goto(at, false);
    e->anchor = at;
    e_goto(at + n, true);                               // the match, selected
}

static void e_replace(void)
{
    ed_t *e = &s_e;
    dlg_t d = {.title = "Replace", .lines = {"Search for:"}, .nlines = 1, .buttons = k_ok_cancel, .nbuttons = 2,
               .input = e->pat, .input_len = sizeof(e->pat)};
    if (dialog(&d) != 0 || !e->pat[0]) return;
    dlg_t d2 = {.title = "Replace", .lines = {"Replace with:"}, .nlines = 1, .buttons = k_ok_cancel, .nbuttons = 2,
                .input = e->with, .input_len = sizeof(e->with)};
    if (dialog(&d2) != 0) return;
    uint8_t w[64];
    int wn = to_utf8(e->with, w, sizeof(w)), count = 0;
    bool all = false;
    size_t from = e->cur, at, n;
    static const char *const b[] = {"&Yes", "&No", "A&ll", "&Abort"};
    while (e_find(e->pat, from, false, &at, &n)) {
        e->sel = false;
        e_goto(at, false);
        e->anchor = at;
        e_goto(at + n, true);
        e_scroll();
        int c = 0;
        if (!all) {
            dlg_t q = {.title = "Replace", .lines = {"Replace this one?"}, .nlines = 1, .buttons = b, .nbuttons = 4};
            c = dialog(&q);
        }
        if (c < 0 || c == 3) break;
        if (c == 2) all = true;
        if (c == 1) {
            from = at + 1;
            continue;
        }
        e->sel = false;
        const int u0 = e->nundo;
        e_del(at, n, true);
        e_goto(at, false);
        e_ins(at, w, wn, true);
        undo_chain(u0);
        from = at + wn;
        count++;
    }
    e->sel = false;
    e_msg("%d replaced", count);
}

static void e_goto_line(void)
{
    ed_t *e = &s_e;
    char in[16] = "";
    dlg_t d = {.title = "Go to line", .lines = {"Line number:"}, .nlines = 1, .buttons = k_ok_cancel, .nbuttons = 2,
               .input = in, .input_len = sizeof(in)};
    if (dialog(&d) != 0) return;
    long want = strtol(in, NULL, 10), l = 1;
    if (want < 1) return;
    size_t p = 0, n = gb_len(&e->g);
    for (; p < n && l < want; p++) l += gb_at(&e->g, p) == '\n';
    e->sel = e->marking = false;
    e_goto(p, false);
}

// F5 / F6: the selection copied / moved to the cursor (mcedit's block commands)
static void e_block(bool move)
{
    ed_t *e = &s_e;
    size_t a, b;
    if (!e->sel) {
        e_msg("No block: F3 or Shift marks one");
        return;
    }
    sel_range(&a, &b);
    if (e->cur > a && e->cur < b) return;
    size_t n = b - a;
    uint8_t *t = bigm(n ? n : 1);
    if (!t) return;
    gb_copy(&e->g, a, n, t);
    size_t at = e->cur;
    const int u0 = e->nundo;
    e->sel = e->marking = false;
    e_ins(at, t, n, true);
    if (move) e_del(at <= a ? a + n : a, n, true), undo_chain(u0);
    free(t);
}

static int e_ask_save(void)                             // 0 saved / discard: go on; -1 stay
{
    ed_t *e = &s_e;
    if (!e->modified) return 0;
    static const char *const b[] = {"&Save", "&Discard", "&Cancel"};
    char l1[300];
    snprintf(l1, sizeof(l1), "Save the changes to %s?", e->name);
    dlg_t d = {.title = "Quit", .lines = {l1}, .nlines = 1, .buttons = b, .nbuttons = 3};
    int c = dialog(&d);
    if (c == 0) return e_save() ? 0 : -1;
    return c == 1 ? 0 : -1;
}

static void e_help(void)
{
    static const char *const t[] = {
        "Arrows, PgUp/PgDn, Home/End  move",
        "Ctrl-Home/End file  Ctrl-arrows words",
        "Shift + moves  select   F3  mark block",
        "Esc  unmark            Ctrl-A  all",
        "Ctrl-C / X / V  copy, cut, paste",
        "F5 / F6  copy / move the block here",
        "F8  delete the block  Ctrl-Y  the line",
        "Ctrl-Z, Ctrl-U  undo",
        "F7, Ctrl-F search   Shift-F7 next",
        "F4  replace   Ctrl-G, Alt-L  go to line",
        "F2, Ctrl-S  save    F9  menu, Save as",
        "Ins  overwrite      F10, Esc  quit",
        "F11  mode           F12  video standard",
        "Pad: d-pad to move, L1 / R1 to page,",   // RASPMETAL: "KEY to do"
        "  Y or Home for the menu, B to quit",
    };
    show_text("Editor", t, sizeof(t) / sizeof(t[0]));
}

static bool e_menu(void)                                // true: quit
{
    static const char *const items[] = {
        "Save\tF2", "Save as...", "Undo\tCtrl-Z", "Mark block\tF3", "Copy\tCtrl-C", "Cut\tCtrl-X",
        "Paste\tCtrl-V", "Select all\tCtrl-A", "Copy block here\tF5", "Move block here\tF6", "Delete block\tF8",
        "Delete line\tCtrl-Y", "Search\tF7", "Search next\tShift-F7", "Replace\tF4", "Go to line\tCtrl-G",
        "Insert / overwrite\tIns", "Keys\tF1", "Quit\tF10",
    };
    static int last;
    ed_t *e = &s_e;
    int c = popup("Editor", items, sizeof(items) / sizeof(items[0]), last);
    if (c < 0) return false;
    last = c;
    size_t a, b;
    switch (c) {
    case 0: e_save(); break;
    case 1: e_save_as(); break;
    case 2: e_undo(); break;
    case 3: e_mark(); break;
    case 4: if (e->sel) sel_range(&a, &b), clip_set(a, b); break;
    case 5: if (e->sel) sel_range(&a, &b), clip_set(a, b), sel_delete(); break;
    case 6: if (s_clip) e_type(s_clip, s_cliplen); break;
    case 7: e->sel = true, e->persist = false, e->marking = false, e->anchor = 0, e_goto(gb_len(&e->g), true); break;
    case 8: e_block(false); break;
    case 9: e_block(true); break;
    case 10: sel_delete(); break;
    case 11: { size_t ls = e_lstart(e->cur), le = e_lend(ls); e_goto(ls, false); e_del(ls, e_next(le) - ls, true); } break;
    case 12: e_search(false); break;
    case 13: e_search(true); break;
    case 14: e_replace(); break;
    case 15: e_goto_line(); break;
    case 16: e->ovr = !e->ovr; break;
    case 17: e_help(); break;
    case 18: return e_ask_save() == 0;
    }
    return false;
}

static void edit_file(const char *dir, const char *name)
{
    ed_t *e = &s_e;
    s_e_boot_ok = false;
    char path[PATHLEN + 280];
    fpath(path, sizeof(path), dir, name);
    FILINFO fi;
    bool exists = f_stat(path, &fi) == FR_OK;
    if (exists && (fi.fattrib & AM_DIR)) return;
    if (exists && fi.fsize > s_ed_max) {
        char l1[64];
        snprintf(l1, sizeof(l1), "Too big for the editor (%u KB):", (unsigned)(s_ed_max >> 10));
        alert("Edit", l1, "F3 to view");        // RASPMETAL: "KEY to do"
        return;
    }
    const int64_t t0 = fmp_us();
    size_t size = exists ? fi.fsize : 0, cap = size + (s_ed_max > 64 * 1024 ? 256 * 1024 : 4 * 1024);
    memset(&e->g, 0, sizeof(e->g));
    e->g.b = bigm(cap);
    if (!e->undo) e->undo = bigm(s_undo_recs * sizeof(undo_t));
    if (!e->ubuf) e->ubuf = bigm(s_undo_bytes);
    if (!e->g.b || !e->undo || !e->ubuf) {
        free(e->g.b);
        e->g.b = NULL;
        alert("Edit", "Out of memory", NULL);
        return;
    }
    e->g.cap = cap, e->g.gs = 0, e->g.ge = cap - size;  // the text at the end, the gap before it
    if (size) {
        UINT br = 0;
        FRESULT r = f_open(s_in, path, FA_READ);
        if (r == FR_OK) r = read_any(s_in, e->g.b + e->g.ge, size, &br), f_close(s_in);
        if (r != FR_OK || br != size) {
            free(e->g.b);
            e->g.b = NULL;
            alert("Edit", "Cannot read the file:", fr_text(r));
            return;
        }
        bool bin = false;
        for (size_t i = 0; i < size && i < 512 && !bin; i++) bin = e->g.b[e->g.ge + i] == 0;
        if (bin) {
            dlg_t d = {.title = "Edit", .lines = {"This looks like a binary file.", "Edit it anyway?"}, .nlines = 2,
                       .buttons = k_yes_no, .nbuttons = 2, .sel = 1};
            if (dialog(&d) != 0) {
                free(e->g.b);
                e->g.b = NULL;
                return;
            }
        }
    }
    strlcpy(e->dir, dir, sizeof(e->dir));
    strlcpy(e->name, name, sizeof(e->name));
    e->cur = e->top = e->anchor = e->mend = 0;
    e->sel = e->persist = e->marking = e->modified = e->ovr = false;
    e->hscroll = e->want = 0;
    e->line = 1;
    e->lines = 1 + count_nl(&e->g, 0, size);
    e->crlf = e->tabs = false;
    for (size_t i = 0; i < size && i < 65536; i++) {
        int c = gb_at(&e->g, i);
        if (c == '\t') e->tabs = true;
        if (c == '\n') {
            if (i && gb_at(&e->g, i - 1) == '\r') e->crlf = true;
            if (i > 4096) break;
        }
    }
    e->nundo = 0, e->uused = 0, e->saved = 0;
    e->msg[0] = 0;
    if (!exists) e_msg("New file");
    s_bg = ed_draw;
    flush_input();
    FM_LOG("fm_edit file=\"%s\" bytes=%lu lines=%ld crlf=%d tabs=%d ms=%lld", name, (unsigned long)size,
             e->lines, e->crlf, e->tabs, (long long)((fmp_us() - t0) / 1000));
    for (;;) {
        e_scroll();
        ed_draw();
        present();
        in_t in;
        read_in(&in);
        if (!s_on) break;
        if (in.mouse && (in.mclick & 1) && in.my >= 1 && in.my <= ED_ROWS) {     // RASPMETAL: a click (R9)
            size_t p = e->top;
            const size_t n0 = gb_len(&e->g);
            for (int r = 1; r < in.my && e_lend(p) < n0; r++) p = e_next(e_lend(p));
            e->want = in.mx + e->hscroll;
            e_goto(e_atcol(p, e->want), in.shift);
        }
        bool sh = in.shift, quit = false, skip_del = false;
        size_t n = gb_len(&e->g), ls = e_lstart(e->cur);
        // moves (the keyboard's and the pads' own repeat)
        if (rep(&in, KEY_UP, B_UP) && ls > 0) {
            e_goto(e_atcol(e_lstart(ls - 1), e->want), sh);
        } else if (rep(&in, KEY_DOWN, B_DOWN) && e_lend(ls) < n) {
            size_t nx = e_next(e_lend(ls));
            e_goto(e_atcol(nx, e->want), sh);
        } else if (rep(&in, KEY_PGUP, B_LB)) {
            size_t p = ls;
            for (int i = 0; i < ED_ROWS - 1 && p > 0; i++) p = e_lstart(p - 1);
            for (int i = 0; i < ED_ROWS - 1 && e->top > 0; i++) e->top = e_lstart(e->top - 1);
            e_goto(e_atcol(p, e->want), sh);
        } else if (rep(&in, KEY_PGDN, B_RB)) {
            size_t p = ls;
            for (int i = 0; i < ED_ROWS - 1 && e_lend(p) < n; i++) p = e_next(e_lend(p));
            e_goto(e_atcol(p, e->want), sh);
        } else {
            bool horiz = true;
            if (rep(&in, KEY_LEFT, B_LEFT)) {
                size_t p = e_prev(e->cur);
                if (in.ctrl) {                          // a word to the left
                    while (p > 0 && !isalnum(gb_at(&e->g, p))) p--;
                    while (p > 0 && isalnum(gb_at(&e->g, p - 1))) p--;
                }
                e_goto(p, sh);
            } else if (rep(&in, KEY_RIGHT, B_RIGHT)) {
                size_t p = e_next(e->cur);
                if (in.ctrl) {
                    while (p < n && isalnum(gb_at(&e->g, p))) p++;
                    while (p < n && !isalnum(gb_at(&e->g, p))) p++;
                }
                e_goto(p, sh);
            } else if (kp(&in, KEY_HOME)) {
                e_goto(in.ctrl ? 0 : ls, sh);
            } else if (kp(&in, KEY_END)) {
                e_goto(in.ctrl ? n : e_lend(e->cur), sh);
            } else {
                horiz = false;
            }
            if (horiz) e->want = e_col(e->cur);
        }
        // Ctrl / Shift / Alt keys and the function keys
        size_t a, b;
        if (in.ctrl && kp(&in, KEY_INS) && e->sel) sel_range(&a, &b), clip_set(a, b), e_msg("Copied");
        if (in.shift && kp(&in, KEY_INS) && s_clip) e_type(s_clip, s_cliplen);
        if (in.shift && kp(&in, KEY_DEL) && e->sel) sel_range(&a, &b), clip_set(a, b), sel_delete(), skip_del = true;
        if (!in.ctrl && !in.shift && kp(&in, KEY_INS)) e->ovr = !e->ovr;
        if (in.ctrl) {
            if (kp(&in, 0x06) && e->sel) sel_range(&a, &b), clip_set(a, b), e_msg("Copied");           // C
            if (kp(&in, 0x1B) && e->sel) sel_range(&a, &b), clip_set(a, b), sel_delete();              // X
            if (kp(&in, 0x19) && s_clip) e_type(s_clip, s_cliplen);                                    // V
            if (kp(&in, 0x1D) || kp(&in, 0x18)) e_undo();                                              // Z, U
            if (kp(&in, 0x04)) {                                                                       // A
                e->sel = true, e->persist = false, e->marking = false, e->anchor = 0;
                e_goto(n, true);
            }
            if (kp(&in, 0x1C)) {                                                                       // Y
                size_t le = e_lend(ls);
                e->sel = false;
                e_goto(ls, false);
                e_del(ls, e_next(le) - ls, true);
            }
            if (kp(&in, 0x16)) e_save();                                                               // S
            if (kp(&in, 0x0A)) e_goto_line();                                                          // G
            if (kp(&in, 0x09)) e_search(false);                                                        // F
        }
        if (in.alt && kp(&in, 0x0F)) e_goto_line();                                                    // Alt-L
        if (!in.ctrl && !in.alt) {
            if (kp(&in, KEY_F(1))) e_help();
            if (kp(&in, KEY_F(2))) e_save();
            if (kp(&in, KEY_F(3))) e_mark();
            if (kp(&in, KEY_F(4))) e_replace();
            if (kp(&in, KEY_F(5))) e_block(false);
            if (kp(&in, KEY_F(6))) e_block(true);
            if (kp(&in, KEY_F(7))) e_search(in.shift);
            if (kp(&in, KEY_F(8))) sel_delete();
        }
        if ((!in.ctrl && !in.alt && kp(&in, KEY_F(9))) || (in.btn & (B_Y | B_HOME))) quit = e_menu();
        if ((!in.ctrl && !in.alt && kp(&in, KEY_F(10))) || (in.btn & B_B)) quit = e_ask_save() == 0;
        // typed text
        int c;
        while (!quit && (c = getch()) >= 0) {
            if (in.ctrl || in.alt) continue;
            if (c == 27) {
                if (e->sel) e->sel = e->marking = false;
                else quit = e_ask_save() == 0;
            } else if (c == '\r') {
                e_newline();
            } else if (c == 8) {
                if (!sel_delete() && e->cur > 0) {
                    size_t p = e_prev(e->cur);
                    e_del(p, e->cur - p, true);
                }
            } else if (c == 127) {
                if (!skip_del && !sel_delete() && e->cur < gb_len(&e->g)) e_del(e->cur, e_next(e->cur) - e->cur, true);
            } else if (c == '\t') {
                if (e->tabs) {
                    e_type((const uint8_t *)"\t", 1);
                } else {
                    int sp = 4 - e_col(e->cur) % 4;
                    e_type((const uint8_t *)"    ", sp);
                }
            } else if (c >= 0x20 && c != 0x7F) {
                uint8_t u[4];
                e_type(u, utf8((uint32_t)c, u));
            } else {
                continue;
            }
            e->want = e_col(e->cur);
        }
        if (quit) break;
    }
    free(e->g.b);
    e->g.b = NULL;
    s_bg = draw_all;
    flush_input();
    for (int i = 0; i < 2; i++) {                       // the file's new size and date; a new file
        panel_t *q = &s_p[i];
        if (!strcmp(q->dir, e->dir)) load(q, i == s_act ? e->name : (q->n ? q->ent[q->cur].name : NULL));
    }
    refresh_space();
}

// Shift-F4: a new file in the active panel's folder (an existing name opens it)
static void new_file(void)
{
    panel_t *p = &s_p[s_act];
    char name[256] = "";
    dlg_t d = {.title = "New file", .lines = {"Name of the new file:"}, .nlines = 1, .buttons = k_ok_cancel,
               .nbuttons = 2, .input = name, .input_len = sizeof(name)};
    if (dialog(&d) != 0 || !name[0] || strchr(name, '/')) return;
    edit_file(p->dir, name);
}

/* ---------- the loop ---------- */

// RASPMETAL: the active panel is a tree (R7): its keys, and the panels' own (Tab, the menu, F1, F10,
// Ctrl-U, Alt-O, Alt-I)
static void tree_frame(in_t *in)
{
    const int c = s_act;
    bool enter, leave, tab;
    tree_keys(in, c, R_SEP - 1, false, &enter, &leave, &tab);
    if (enter) tree_enter(c);                           // the other panel there; the tree stays
    if (tab || (in->btn & (B_LEFT | B_RIGHT))) s_act = !s_act;
    if (in->ctrl && kp(in, 0x18)) swap_panels();                              // Ctrl-U
    if (in->alt && (kp(in, 0x12) || kp(in, 0x0C))) other_panel_here(kp(in, 0x12));   // Alt-O, Alt-I
    if (!in->ctrl && !in->alt) {
        if (kp(in, KEY_F(1))) help();
        if (kp(in, KEY_F(9))) menu_f9();
        if (kp(in, KEY_F(10))) fm_close();
    }
    if (in->btn & (B_Y | B_HOME)) menu_f9();
}

static void fm_frame(void)
{
    panel_t *p = &s_p[s_act];
    in_t in;
    read_in(&in);
    if (!s_on) return;
    if (in.mouse && in.mclick) {                        // RASPMETAL: a click (R9)
        panel_click(&in);
        if (!s_on) return;
        draw_all();
        present();
        return;
    }
    if (s_tree[s_act]) {
        tree_frame(&in);
        if (!s_on) return;
        draw_all();
        present();
        return;
    }
    int vis = visible(p);
    bool moved = false;
    if (rep(&in, KEY_UP, B_UP)) {
        if (in.shift && p->n) set_sel(p, &p->ent[p->cur], !p->ent[p->cur].sel);
        p->cur--, moved = true;
    }
    if (rep(&in, KEY_DOWN, B_DOWN)) {
        if (in.shift && p->n) set_sel(p, &p->ent[p->cur], !p->ent[p->cur].sel);
        p->cur++, moved = true;
    }
    if (rep(&in, KEY_PGUP, B_LB)) {
        if (in.ctrl) cd(p, "..");
        else p->cur -= vis - 1, moved = true;
    }
    if (rep(&in, KEY_PGDN, B_RB)) {
        if (in.ctrl && p->n && (p->ent[p->cur].attr & AM_DIR)) cd(p, p->ent[p->cur].name);
        else if (!in.ctrl) p->cur += vis - 1, moved = true;
    }
    if (kp(&in, KEY_HOME)) p->cur = 0, moved = true;
    if (kp(&in, KEY_END)) p->cur = p->n - 1, moved = true;
    if (kp(&in, KEY_LEFT) && p->brief) p->cur -= LROWS, moved = true;
    if (kp(&in, KEY_RIGHT) && p->brief) p->cur += LROWS, moved = true;
    if (in.btn & (B_LEFT | B_RIGHT)) s_act = !s_act, moved = true;
    if ((rep(&in, KEY_INS, B_X) || (in.ctrl && kp(&in, 0x17))) && p->n) {   // Ctrl-T
        set_sel(p, &p->ent[p->cur], !p->ent[p->cur].sel);
        p->cur++, moved = true;
    }
    // a command ends a quick search (typing only extends it)
    bool fkey = false;
    for (int f = 1; f <= 12; f++) fkey |= kp(&in, KEY_F(f));
    if (moved || fkey || in.btn || ((in.ctrl || in.alt) && in.nkeys)) s_qsn = 0, s_qs[0] = 0;
    clamp(p);
    // keys with Ctrl / Alt, and the function keys
    bool kp_used = false;
    if (in.ctrl) {
        if (kp(&in, KEY_SPACE)) dir_sizes();
        if (kp(&in, 0x15)) card_check(), reload_all();          // R
        if (kp(&in, 0x18)) swap_panels();                       // U
        if (kp(&in, 0x14)) s_qview = !s_qview, s_info = false;  // Q
        for (int f = 3; f <= 6; f++)
            if (kp(&in, KEY_F(f))) sort_by(p, f == 3 ? SORT_NAME : f == 4 ? SORT_EXT : f == 5 ? SORT_DATE : SORT_SIZE);
    } else if (in.alt) {
        if (kp(&in, 0x17)) p->brief = !p->brief;               // T
        if (kp(&in, 0x37)) s_hidden = !s_hidden, reload_all();  // .
        if (kp(&in, 0x12) || kp(&in, 0x0C)) other_panel_here(kp(&in, 0x12));   // O, I: the other panel here
    } else {
        if (kp(&in, KEY_F(1))) help();
        if (kp(&in, KEY_F(2))) s_info = !s_info, s_qview = false;
        if (kp(&in, KEY_F(3)) && p->n && !(p->ent[p->cur].attr & AM_DIR)) view_file(p, &p->ent[p->cur]);
        if (kp(&in, KEY_F(4))) {
            if (in.shift) new_file();
            else if (p->n && !(p->ent[p->cur].attr & AM_DIR)) edit_file(p->dir, p->ent[p->cur].name);
        }
        if (kp(&in, KEY_F(5))) copy_or_move(false);
        if (kp(&in, KEY_F(6))) copy_or_move(true);
        if (kp(&in, KEY_F(7))) make_dir();
        if (kp(&in, KEY_F(8)) || kp(&in, KEY_DEL)) delete_sel();
        if (kp(&in, KEY_F(9))) menu_f9();
        if (kp(&in, KEY_F(10))) fm_close();
        if (kp(&in, KEY_KPPLUS)) select_pattern(0), kp_used = true;
        if (kp(&in, KEY_KPMINUS)) select_pattern(1), kp_used = true;
        if (kp(&in, KEY_KPSTAR)) select_pattern(2), kp_used = true;
    }
    if (in.btn & (B_Y | B_HOME)) menu_f9();
    p = &s_p[s_act];                                    // a swap may have moved it
    if (in.btn & B_A && p->n) {
        if (p->ent[p->cur].attr & AM_DIR) cd(p, p->ent[p->cur].name);
        else open_file(p, &p->ent[p->cur]);
    }
    if (in.btn & B_B && strcmp(p->dir, "/")) cd(p, "..");
    int c;
    while (s_on && (c = getch()) >= 0) {
        if (kp_used || in.ctrl || in.alt) continue;     // the keypad's + - * typed too
        if (c == '\t') {
            s_act = !s_act;
            s_qsn = 0, s_qs[0] = 0;
            p = &s_p[s_act];
        } else if (c == '\r') {
            s_qsn = 0, s_qs[0] = 0;
            if (p->n && (p->ent[p->cur].attr & AM_DIR)) cd(p, p->ent[p->cur].name);
            else if (p->n) open_file(p, &p->ent[p->cur]);
        } else if (c == 27) {
            s_qsn = 0, s_qs[0] = 0;
        } else if (c == 8 && !s_qsn) {
            if (strcmp(p->dir, "/")) cd(p, "..");
        } else if (c == 127) {
            // Delete: handled as a key (F8)
        } else {
            quick_search(p, c);
        }
    }
    if (!s_on) return;
    draw_all();
    present();
}

/* ---------- open / close, console ---------- */

static void free_all(void)
{
    for (int i = 0; i < 2; i++) {
        free(s_p[i].ent);
        free(s_p[i].arena);
        s_p[i].ent = NULL;
        s_p[i].arena = NULL;
        s_p[i].n = 0;
    }
    free(s_in);
    free(s_out);
    free(s_idx);
    free(g_ch);
    free(g_at);
    free(g_dirty);
    free(s_qv.buf);
    free(s_bounce);
    s_bounce = NULL;
    free(s_e.undo);
    free(s_e.ubuf);
    free(s_clip);
    free(s_tn);                                         // RASPMETAL: the tree's (R7)
    free(s_tarena);
    free(s_tvis);
    free(s_tdep);
    free(s_tmask);
    free(s_tlast);
    s_tn = NULL;
    s_tarena = NULL;
    s_tvis = NULL;
    s_tdep = NULL;
    s_tmask = NULL;
    s_tlast = NULL;
    s_ntn = 0;
    s_e.undo = NULL;
    s_e.ubuf = NULL;
    s_clip = NULL;
    s_cliplen = 0;
    s_in = s_out = NULL;
    s_idx = NULL;
    g_ch = g_at = g_dirty = NULL;
    s_qv.buf = NULL;
    s_qv.key[0] = 0;
    s_inf.key[0] = 0;
}

// RASPMETAL: big limits in ordinary memory (the ESP32's PSRAM had 4096 entries, 128 KB of names, a
// 64 KB window, 2 MB in the editor)
static void fm_main(void)
{
    const size_t cells = MAXCOLS * MAXROWS;
    s_ent_max = 65536;
    s_arena = 4 * 1024 * 1024;
    s_vwin = 1024 * 1024;
    s_ed_max = 64 * 1024 * 1024;
    s_undo_recs = 65536;
    s_undo_bytes = 8 * 1024 * 1024;
    for (int i = 0; i < 2; i++) {
        s_p[i].ent = big(s_ent_max * sizeof(ent_t));
        s_p[i].arena = big(s_arena);
    }
    s_in = ram(sizeof(FIL));
    s_idx = big(s_ent_max * sizeof(int));
    s_bounce = malloc(BOUNCE);
    g_ch = ram(cells);
    g_at = ram(cells);
    g_dirty = ram(cells / 8);
    s_tn = big(TREE_MAX * sizeof(tnode_t));             // RASPMETAL: the tree (R7)
    s_tarena = big(TREE_ARENA);
    s_tvis = big(TREE_MAX * sizeof(int));
    s_tdep = big(TREE_MAX);
    s_tmask = big(TREE_MAX * sizeof(uint64_t));
    s_tlast = big(TREE_MAX * sizeof(bool));
    s_ntn = 0;
    if (!s_p[0].ent || !s_p[1].ent || !s_p[0].arena || !s_p[1].arena || !s_in || !s_idx || !s_bounce || !g_ch ||
        !g_at || !g_dirty || !s_tn || !s_tarena || !s_tvis || !s_tdep || !s_tmask || !s_tlast) {
        FM_LOG("no memory for the file manager");
        free_all();
        return;
    }
    set_frame();
    grid_reset();
    card_check();
    s_toast[0] = 0;                                     // RASPMETAL: a fresh start (the drafts' runs follow)
    s_ptr_on = false;
    char kb[8];
    fmp_get_setting("keyboard", kb, sizeof(kb));        // RASPMETAL: the card's keyboard (R15)
    fmp_set_keyboard(!strcmp(kb, "es") ? 1 : 0);
    s_on = true;
    s_busy = false;
    s_bg = draw_all;
    if (!s_dirs_set) {
        strcpy(s_p[0].dir, "/");
        strcpy(s_p[1].dir, "/APPS");
        s_dirs_set = true;
    }
    reload_all();
    flush_input();
    FM_LOG("fm open drive=%d mode=%d (%s) %dx%d entries=%d names=%u window=%u", s_drive, fmp_mode(), s_lay.name,
           COLS, ROWS, s_ent_max, (unsigned)s_arena, (unsigned)s_vwin);
    while (s_on) {
        fm_frame();
    }
    for (int k = 0; k < FMP_IMAGES; k++) {              // RASPMETAL: the images closed on leaving
        if (s_img[k][0]) {
            fmp_image_close(k);
            s_img[k][0] = 0;
        }
    }
    free_all();
    FM_LOG("fm close");
}

// RASPMETAL: the platform runs it on its main task (the ESP32 gave it a task of its own); leaving it
// goes where the platform says (fmp_exit: the launcher, or the app's own screens)
void fm_run(void)
{
    fm_main();
    FM_LOG("fm left");
    fmp_exit();
}

// RASPMETAL: the platform makes it leave (MetalNext: a pad's Home held 2 s), from inside a step: every loop
// ends as at F10, a copy stopping as at its Cancel
void fm_leave(void)
{
    fm_close();
}

// The link's `fm` (the ESP32's console `fm`): asked at a present(), between steps, so the state is
// whole (RASPMETAL: into a buffer, the platform replies)
void fm_state(char *out, size_t len)
{
    size_t n = snprintf(out, len, "open %d screen %s active %d info %d hidden %d drive %d mode %d (%s) video %s "
                        "cols %d rows %d free_mb %llu", s_on, s_bg == view_draw ? "view" : s_qview ? "quick" : "panels",
                        s_act, s_info, s_hidden, s_drive, fmp_mode(), s_lay.name ? s_lay.name : "-", fmp_video_name(),
                        COLS, ROWS, (unsigned long long)(s_free >> 20));
    for (int k = 0; k < FMP_IMAGES; k++) {              // RASPMETAL: "image", "image2"
        if (s_img[k][0] && n < len)
            n += snprintf(out + n, len - n, " image%s \"%s\" image%s_free_mb %llu", k ? "2" : "", s_img[k],
                          k ? "2" : "", (unsigned long long)(s_ifree[k] >> 20));
    }
    for (int i = 0; i < 2 && n < len; i++) {
        const panel_t *p = &s_p[i];
        n += snprintf(out + n, len - n, " p%d %s n %d cur \"%s\" sel %d sort %s%s%s", i, p->dir[0] ? p->dir : "-", p->n,
                      p->n && p->ent ? p->ent[p->cur].name : "", p->nsel, k_sort_names[p->sort], p->rev ? ",rev" : "",
                      p->brief ? " brief" : "");
    }
}
