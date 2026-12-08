
#include <stdio.h>
#include <string.h>
#include <defs.h>
#include <wc_api.h>
#include "tsconf.h"
#include <esp_spi_defs.h>

#include <wc_api.c>
#include <esp32.c>

// This used to be `const u8 state_esp = 0;`, written to via `*(u8*)&state_esp`
// as a code-size trick (skip GSINIT zero-init - a const's value is already
// known at compile time). That's undefined behavior (modifying a const
// object), and SDCC 4.6.0's more aggressive optimizer exploited it (folded
// `state_esp != 1` to a compile-time-constant `true`), so it was replaced
// with a plain global on the assumption that BSS zero-init makes it start
// at 0. That assumption was WRONG for this project: crt0.s never calls
// GSINIT (just `jp _main`), and hex2bin fills any address with no real hex
// record with 0xFF, not 0 - confirmed by reading obj/out.bin directly at
// state_esp's address (0xA800), which held 0xFF. So a truly-uninitialized
// global here always reads 0xFF on load, `!state_esp` is always false,
// esp_init() never runs, and error_esp() fires unconditionally - this is
// what actually broke esp32 detection, not (only) the const-UB optimizer
// fold. Fix: give it a real (non-zero) initializer so SDCC places it in the
// _DATA area with actual bytes in the loaded blob (like the original const
// did), and check against the real fill/sentinel value instead of 0.
u8 state_esp = 0xFF;

#define FS_BUF_SIZE 0x1000
u8 fs_buf[FS_BUF_SIZE]; // at 0xAE00 (_PAGE2 to get page)

u16 ret_sp;
u32 filesize;
u8 file_ext;
u8 call_type;
u8 last_esp_status;   // set by play_xm() on failure, so the caller can pick a specific error message

// STEP 2 of the gradual reintroduction: filename capture, re-enabled.
u16 p_file_name;   // pointer to the open file's name, valid only at entry (#4000-#7FFF window)
char file_name[33];

// STEP 3 of the gradual reintroduction: live stats.
u32 total_samples;
u8 xm_handle;

// Set right after a successful play_xm() (track is genuinely PLAYING at that
// point); compared against TRACK_GET_INFO's ESP_REG_TRACK_STATUS on every
// poll so a PLAYING->STOPPED transition (loop limit reached, track stopped
// itself) can be told apart from a track that was simply never started.
u8 last_track_status;

// --- Extensions ---------------------------
// file_ext is the matched entry's index into wc_h.c's ext[] table, so this
// enum must stay in the same order as that array (XM, XMZ, S3M).
enum
{
  EXT_XM,
  EXT_XMZ,
  EXT_S3M,
};

// --- Windows ------------------------------
// STEP 1 of the gradual reintroduction: bigger, fixed position (not
// auto-center) - no wc_prsrw() calls yet, still just static wnd_txt like
// before. This exact size/position was already confirmed stable on its own
// earlier (before wc_prsrw/live-info were layered on top).
// win_xm_tpl is the compile-time template (const -> lands in CODE, so its
// bytes are genuinely baked into the loaded blob - unlike a non-const
// initialized global here, which would NOT be: this project's crt0.s never
// calls GSINIT, so _INITIALIZED-area bytes are simply absent from out.bin
// and read back as hex2bin's 0xFF fill regardless of the initializer given
// (confirmed by inspecting obj/out.bin - state_esp's own "give it a real
// initializer" fix above only works because 0xFF was picked to coincide
// with that fill value, not because the initializer is actually emitted).
// win_xm (below) is the mutable, actually-used instance: memcpy'd from this
// template at the point of use (see main_start()), then y_pos is patched to
// the real HEI-based center (HEI = screen height, 25/30/36 rows, see
// wc_api.h - WC's own 255,255 "auto-center" sentinel doesn't work on this
// WC build, see win_about's history below).
const WC_TX_WINDOW win_xm_tpl =
{
  /* window with header and text + shadow (0x80) */  WC_WIND_HDR_TXT | 0x80,
  /* cursor color mask             */  0,
  /* X,Y (position)                */  25, 10,   // both placeholders, overwritten at runtime - see main_start()
  /* W,H (size)                    */  40, 12,
  /* paper/ink (window color)      */  0x70,   // white paper, black ink/border - matches VGMPLAY.WMF's CLR_WIN = WC_COLOR(WC_WHITE, WC_BLACK)
  /* -reserved-                    */  0,
  /* window restore buffer address */  0,
  /* separators                    */  0, 0,
  /* header text                   */  "\x0E" " XM/XMZ/S3M Player v0.1 ",
  /* footer text                   */  "",
  /* window text                   */  ""   // replaced by the dynamic "Status:" line, see xm_set_status()
};

// The actually-used, mutable instance - populated via memcpy from win_xm_tpl
// (see main_start()). Left without an initializer here on purpose: it would
// be silently ignored by this project's crt0.s anyway (see comment above),
// and an explicit memcpy at point of use is clearer than relying on that.
WC_TX_WINDOW win_xm;

// win_about_tpl/win_about follow the exact same const-template + memcpy'd-
// instance split as win_xm_tpl/win_xm above, for the same reason.
const WC_TX_WINDOW win_about_tpl =
{
  /* window with header and text   */  WC_WIND_HDR_TXT,
  /* cursor color mask             */  0,
  /* X,Y (position)                */  22, 10,   // both placeholders, overwritten at runtime - see about(). Screen
                                                  // width is NOT always 80: WC has three text modes - 90x36, 80x25,
                                                  // 80x30 (user-confirmed) - so width depends on HEI same as height
                                                  // does. (255,255 "auto-center" made the window not appear at all
                                                  // on this WC build, see project memory - not retried here.)
  /* W,H (size)                    */  36, 7,    // +1 row for the 2nd centered line, +1 more for the blank line
                                                  // before the player name below
  /* paper/ink (window color)      */  0x70,   // matches win_xm_tpl's own color (white paper, black ink) - was
                                                  // 0x4F before, per explicit request to make About look the same
  /* -reserved-                    */  0,
  /* window restore buffer address */  0,
  /* separators                    */  0, 0,
  /* header text                   */  "\x0E" " About ",
  /* footer text                   */  "",
  /* window text                   */  "\x0D" "\x0E" "XM Player v0.1" "\x0D" "\x0E" "by Alex Korochinskiy"
                                        // Leading \x0D adds one blank row before the player name (purely cosmetic,
                                        // per request) - see win_about_tpl's height above, bumped to make room.
                                        // Root cause (read straight from WC's own firmware source - WCIF.ASM's
                                        // TXTPR/CNTR/STSCN, not guessed): \x0E centers by scanning FORWARD through
                                        // the text to measure the line's length (STSCN). That scan skips right
                                        // over \x0C,YY (down-shift) without treating it as a line end - only a
                                        // real \x0D or the string's own 0x00 terminate the scan. So with \x0C,01
                                        // between the two lines (as this used to be), line 1's scan ran straight
                                        // through the shift and hit line 2's OWN \x0E before reaching any real
                                        // terminator - STSCN treats hitting a second \x0E mid-scan as a measurement
                                        // failure and CNTR silently skips centering for it. Line 2 always worked
                                        // because nothing follows it but the string's NUL. Using a real \x0D here
                                        // gives line 1's scan a proper stopping point, fixing it - and \x0D moves
                                        // to the next row exactly like \x0C,01 did (both land on Y+1 here), so this
                                        // doesn't change vertical position at all.
};

WC_TX_WINDOW win_about;   // mutable instance - see win_xm's comment above

void xm_set_status(const char *msg);   // defined below, used by error_*() before that point
void xm_set_status_code(const char *msg, u8 code);   // ditto

bool esp_init()
{
  esp_cmd(ESP_CMD_NOP);
  esp_rd_end();
  esp_wr_end();

  // +++ detect

  return true;
}

#include "xm_stream.c"

// Returns false on ESP_ERR_OUT_OF_MEMORY (e.g. file too large for the esp32
// to allocate) so the caller can show an error instead of silently failing.
bool play_xm()
{
  esp_cmd(ESP_CMD_TRACK_STOP);
  esp_wait_busy(100);   // 2s - both should be near-instant
  esp_cmd(ESP_CMD_KILL_OBJECTS);
  esp_wait_busy(100);

  if (file_ext == EXT_XM)
  {
    if (!load_xm_stream()) return false;
    goto context_ready;
  }

  u8 obj_type;
  switch (file_ext)
  {
    case EXT_XMZ: obj_type = OBJ_TYPE_ZIP; break;
    case EXT_S3M: obj_type = OBJ_TYPE_S3M; break;
    default:      obj_type = OBJ_TYPE_XM;  break;
  }

  xm_handle = esp_create_obj(filesize, obj_type);
  last_esp_status = esp_rd_reg8(ESP_REG_STATUS);
  if (last_esp_status != ESP_ST_READY)
    return false;

  u32 sz = filesize;
  u32 offs = 0;

  while (sz)
  {
    u32 s = min(sz, FS_BUF_SIZE);
    u8 sec = (s + 511) >> 9;

    wc_load512((u16)fs_buf, sec);

    esp_wr_reg32(ESP_REG_DATA_SIZE, s);
    esp_wr_reg32(ESP_REG_DATA_OFFSET, offs);
    esp_cmd(ESP_CMD_WRITE_OBJECT);
    esp_wait_status(ESP_ST_DATA_M2S, 100);   // 2s - near-instant state transition
    esp_send_dma((u16)fs_buf, *(u8*)_PAGE2, 512, sec);

    offs += s;
    sz -= s;
  }

  if (file_ext == EXT_XMZ)
  {
    // ESP_CMD_UNZIP's contract (esp_spi_defs.h) is
    // i: ESP_REG_OBJ_HANDLE, ESP_REG_DATA_SIZE, ESP_REG_OBJ_TYPE - the handle
    // must be (re)written explicitly, it's not implied by the last created object.
    esp_wr_reg8(ESP_REG_OBJ_HANDLE, xm_handle);
    esp_wr_reg8(ESP_REG_OBJ_TYPE, OBJ_TYPE_XM);
    esp_wr_reg32(ESP_REG_DATA_SIZE, filesize);
    esp_cmd(ESP_CMD_UNZIP);
    esp_wait_busy(250);   // 5s - decompression time scales with file size

    last_esp_status = esp_rd_reg8(ESP_REG_STATUS);
    if (last_esp_status != ESP_ST_READY)
      return false;
  }

  esp_cmd(ESP_CMD_TRACK_INIT);
  // 500 frames = 10s, comfortably past the firmware's 5s song-length
  // measurement cap (XM_MEASURE_MAX_US in tracker.cpp) - see esp_wait_busy()
  // in esp32.c for why this needs to be real-time-based, not an iteration
  // count (an uncalibrated guess here previously caused ESP_ERR_INV_XM_HANDLE
  // failures on heavier files that legitimately needed close to the full 5s).
  esp_wait_busy(500);

  last_esp_status = esp_rd_reg8(ESP_REG_STATUS);
  if (last_esp_status != ESP_ST_READY)
    return false;

context_ready:
  // Play just one loop instead of looping forever. TRACK_INIT resets the
  // limit back to 0 (infinite), so this must be (re)issued after every
  // TRACK_INIT/TRACK_RESET, not just once.
  esp_wr_reg8(ESP_REG_OBJ_HANDLE, xm_handle);
  esp_wr_reg8(ESP_REG_TRACK_MAX_LOOP_COUNT, 1);
  esp_cmd(ESP_CMD_TRACK_SET_PARAMS);
  esp_wait_busy(100);   // 2s - both should be near-instant

  esp_cmd(ESP_CMD_TRACK_PLAY);
  esp_wait_busy(100);

  last_esp_status = esp_rd_reg8(ESP_REG_STATUS);
  if (last_esp_status != ESP_ST_READY)
    return false;

  return true;
}

// --- Aux functions ------------------------
void wait_esc_key()
{
  while (1)
  {
    __asm
      halt
    __endasm;

    if (wc_key_esc())
      break;
  }
}

void wait_frames(u8 n)
{
  while (n--)
  {
    __asm
      halt
    __endasm;
  }
}

// Screen width isn't fixed at 80 either - WC has three text modes: 90x36,
// 80x25, 80x30 (user-confirmed), so width tracks HEI the same way height
// does (there's no separate documented width system variable to read).
// Matches demyanenko-d/VGMPLAY.WMF's own centering code (src_sdcc/main.c,
// "scr_w = (scr_h >= 36) ? 90 : 80") - same three modes, same mapping.
u8 wc_screen_width()
{
  return (*(u8*)_HEI >= 36) ? 90 : 80;
}

// Clamps to 0 instead of underflowing (u8 wraparound) if the window is ever
// bigger than the screen - matches VGMPLAY.WMF's own centering code, same
// guard.
u8 wc_center(u8 screen_size, u8 win_size)
{
  return (screen_size > win_size) ? (screen_size - win_size) / 2 : 0;
}

void about()
{
  memcpy(&win_about, &win_about_tpl, sizeof(win_about));
  win_about.x_pos = wc_center(wc_screen_width(), win_about.x_size);
  win_about.y_pos = wc_center(*(u8*)_HEI, win_about.y_size);
  wc_prwow(&win_about);
  wait_esc_key();
  wc_rresb(&win_about);
  wc_exit(WC_EXIT);
}

// Shared by the main playback key-poll loop and wait_for_manual_exit() -
// stops the track, kills the esp32 objects, closes the window and hands
// control back to WC with the given signal.
void unload_and_exit(WC_EXIT_SIGNAL sig)
{
  esp_cmd(ESP_CMD_TRACK_STOP);
  esp_wait_busy(100);   // 2s - both should be near-instant
  esp_cmd(ESP_CMD_KILL_OBJECTS);
  esp_wait_busy(100);
  wc_rresb(&win_xm);
  wc_exit(sig);
}

// Space - just leave, no esp32 commands at all: the track keeps playing on
// its own after the plugin exits, only our window/UI goes away.
void leave_playing_and_exit()
{
  wc_rresb(&win_xm);
  wc_exit(WC_EXIT);
}

// Used after an error when stoponerror=1: keeps responding to the same
// navigation keys as normal playback, but issues no esp32 commands and
// touches nothing on screen on its own - only acts once the user actually
// presses PgDn/PgUp/Esc, so the error stays visible for as long as needed.
void wait_for_manual_exit()
{
  while (1)
  {
    __asm
      halt
    __endasm;

    if (wc_key_pgdn() || wc_key_enter())
      unload_and_exit(WC_NEXT_FILE);

    if (wc_key_pgup())
      unload_and_exit(WC_PREV_FILE);

    if (wc_key_esc())
      unload_and_exit(WC_EXIT);
  }
}

// Errors used to open their own separate popup window; now they're just
// another Status value on the already-open win_xm, per user request - one
// less window type to keep track of, and errors show up in the same place
// as everything else instead of a separate modal-looking box.
void error_esp()
{
  // esp_init() currently always returns true (no real detection logic yet,
  // see its "+++ detect" comment), so state_esp is the only thing that can
  // land here - shown anyway for when real detection is added.
  xm_set_status_code("No ESP32 found", state_esp);
  wait_esc_key();
  wc_rresb(&win_xm);
  wc_exit(WC_EXIT);
}

// wc_prm_pl(1) reads the "stoponerror" INI parameter declared in wc_h.c -
// the FIRST (and only) declared parameter, and per WC's own PRM_PL doc
// ("i:A' - номер параметра (от 1 до 8)") that's queried 1-based, not
// 0-based as a third-party reference wrongly suggested (which is why this
// never actually triggered - always asking for a nonexistent parameter 0).
// Option 2 ("1") means stop instead of moving on to the next file; option 1
// ("0", the default) keeps the old auto-advance behavior. 0xFF (param
// missing from an old/malformed header) is treated the same as the default.
u8 stop_on_error()
{
  return wc_prm_pl(1) == 2;
}

void error_oom()
{
  xm_set_status_code("File too large", last_esp_status);

  if (stop_on_error())
    wait_for_manual_exit();

  wait_frames(50);   // show the error for ~1 second (50Hz), then auto-advance
  wc_rresb(&win_xm);
  wc_exit(WC_NEXT_FILE);
}

void error_playback()
{
  xm_set_status_code("Playback error", last_esp_status);

  if (stop_on_error())
    wait_for_manual_exit();

  wait_frames(50);   // show the error for ~1 second (50Hz), then auto-advance
  wc_rresb(&win_xm);
  wc_exit(WC_NEXT_FILE);
}

// STEP 2 of the gradual reintroduction: filename capture, re-enabled.
// Copies the filename out of WC's own buffer (valid only right at entry,
// in the #4000-#7FFF window per plugins/READ_ME.TXT) into our own memory,
// before any paging/esp32 activity might disturb that window.
// TESTED: disabling this alone did NOT fix the "wrong file loading" bug.
void copy_file_name()
{
  u8 *src = (u8*)p_file_name;
  u8 i = 0;

  while (src[i] && i < sizeof(file_name) - 1)
  {
    file_name[i] = src[i];
    i++;
  }
  file_name[i] = 0;
}

// Coloring (PRIAT) via demyanenko-d/VGMPLAY.WMF's wc_prsrw_attr() - our own
// three hand-rolled attempts all corrupted esp32 file loading; retesting
// with their library now that build.bat pins SDCC 4.6.0 + --sdcccall 1.
#define ROW_FILE 2   // row 1 left blank - a gap below the header, was too cramped right against it
// Attribute byte for wc_prsrw_attr() is (paper<<4)|ink, 0=black..7=white
// (confirmed on hardware via the old cyan "File:" caption, 0x45 = paper 4
// green/ink 5 cyan). White paper (7) throughout to match win_xm's own base
// color (0x70). Static captions ("File:", "Status:", "Pattern:", etc.) just
// use plain wc_prsrw() and inherit the window's own black ink - no override
// needed. ATTR_VALUE (blue) is for anything we actually write/update
// (filename, status text, live stats, progress bar); ATTR_ERROR (red)
// overrides that specifically for error text (see xm_set_status_code()).
#define ATTR_VALUE 0x71  // blue on white
#define ATTR_ERROR 0x72  // red on white

// Status: replaces the window's old baked-in "Playing..." text with a
// dynamic field - shows "Loading..." while play_xm() streams the file to
// the esp32 (can take a noticeable while for a big file - without this the
// window opens with just "File:" and nothing else visibly changes until
// playback starts, which reads as a hung interface), then whatever state/
// error is worth surfacing from there on (checked against ESP_REG_STATUS/
// ESP_REG_TRACK_STATUS as those checks get added).
#define ROW_STATUS 3
#define STATUS_VALUE_X 9
#define STATUS_VALUE_WIDTH 24

static char status_buf[STATUS_VALUE_WIDTH];

#define ROW_HINT 10   // one blank row after it, before the bottom border
#define HINT_TEXT "PgUp/PgDn:Track Esc:Stop Space:Leave"

void xm_draw_static_labels()
{
  wc_prsrw(&win_xm, "File:", ROW_FILE, 1, 5);
  wc_prsrw_attr(&win_xm, file_name, ROW_FILE, 7, strlen(file_name), ATTR_VALUE);
  wc_prsrw(&win_xm, "Status:", ROW_STATUS, 1, 7);
  // Centered: 38 usable columns (1..38) minus 36-char HINT_TEXT leaves a
  // 1-column margin each side, so it starts at column 2.
  wc_prsrw(&win_xm, HINT_TEXT, ROW_HINT, 2, sizeof(HINT_TEXT) - 1);
}

// msg must be in #8000-#BFFF (a string literal or a global/static buffer,
// same constraint as every other wc_prsrw() text pointer here) - pads with
// spaces to STATUS_VALUE_WIDTH so a shorter message never leaves stray
// characters from a longer previous one.
void xm_set_status_attr(const char *msg, u8 attr)
{
  u8 i = 0;

  while (msg[i] && i < STATUS_VALUE_WIDTH)
  {
    status_buf[i] = msg[i];
    i++;
  }
  while (i < STATUS_VALUE_WIDTH)
    status_buf[i++] = ' ';

  wc_prsrw_attr(&win_xm, status_buf, ROW_STATUS, STATUS_VALUE_X, STATUS_VALUE_WIDTH, attr);
}

void xm_set_status(const char *msg)
{
  xm_set_status_attr(msg, ATTR_VALUE);
}

// Same as xm_set_status(), but appends " (0xXX)" with the raw esp status/
// error code - for on-screen diagnostics, so a failure doesn't need a
// hardware debugger to tell exactly which ESP_ST_*/ESP_ERR_* value it was.
static char status_code_buf[24];

void xm_set_status_code(const char *msg, u8 code)
{
  static const char hexch[] = "0123456789ABCDEF";
  u8 i = 0;

  while (msg[i] && i < sizeof(status_code_buf) - 7)
  {
    status_code_buf[i] = msg[i];
    i++;
  }

  status_code_buf[i++] = ' ';
  status_code_buf[i++] = '(';
  status_code_buf[i++] = '0';
  status_code_buf[i++] = 'x';
  status_code_buf[i++] = hexch[(code >> 4) & 0xF];
  status_code_buf[i++] = hexch[code & 0xF];
  status_code_buf[i++] = ')';
  status_code_buf[i] = 0;

  xm_set_status_attr(status_code_buf, ATTR_ERROR);
}

// --- Live status display (STEP 3, no coloring - plain wc_prsrw only) -----
#define ROW_STATS 4
#define ROW_TIME  6
#define ROW_BAR   8   // blank rows between each of these for spacing
// Window content is 40 wide with a 1-char border each side (38 usable
// columns, x=1..38) - BAR_X=4/BAR_WIDTH=32 gives a 3-column margin on
// both sides (4-1=3 before, 38-(4+32-1)=3 after). Adjust if the actual
// border turns out different on hardware.
#define BAR_X     4
#define BAR_WIDTH 32

void put_hex2(char *dst, u8 val)
{
  static const char hexch[] = "0123456789ABCDEF";
  dst[0] = hexch[(val >> 4) & 0xF];
  dst[1] = hexch[val & 0xF];
}

void put_dec3(char *dst, u16 val)
{
  dst[0] = '0' + (val / 100) % 10;
  dst[1] = '0' + (val / 10) % 10;
  dst[2] = '0' + val % 10;
}

void put_time(char *dst, u32 sec)
{
  u8 m = (sec / 60) % 100;
  u8 s = sec % 60;

  dst[0] = '0' + (m / 10) % 10;
  dst[1] = '0' + m % 10;
  dst[2] = ':';
  dst[3] = '0' + (s / 10) % 10;
  dst[4] = '0' + s % 10;
}

// wc_prsrw()'s text pointer MUST be in #8000-#BFFF (our own code/data
// window) - but this plugin runs on WC's OWN stack, which lives in a
// DIFFERENT window (#4000-#7FFF, per plugins/READ_ME.TXT: "СЃС‚РµРє... РІ Win 1
// #4000-#7FFF"). Local (stack-allocated) char buffers passed to wc_prsrw()
// are therefore in the WRONG memory window entirely - this is almost
// certainly why xm_draw_static_labels() (string literal + a global array,
// both correctly in #8000-#BFFF) worked, while xm_update_info()'s hexbuf/
// decbuf/timebuf (local variables, silently on WC's stack) corrupted the
// screen. Made static (i.e. real globals in our own DATA segment) to fix.
static char hexbuf[2];
static char decbuf[3];
static char timebuf[5];
static char barbuf[BAR_WIDTH];

// Attribute plane offset for a character cell = (char_addr & 0x3FFF) | 0x0080
// (same convention VGMPLAY.WMF's own progress bar uses on this same TS-Conf
// text hardware) - both planes sit in the #C000-#FFFF window that PRWOW/
// PRSRW/GADRW etc. all leave mapped in on exit. Computed once in
// xm_draw_stats_labels() (window position is fixed for the plugin's
// lifetime) - draw_progress_bar() only ever writes attribute bytes there,
// recoloring the background to grow a solid bar instead of drawing "="/"-"
// characters.
u16 bar_attr_ofs;

#define ATTR_BAR_FILLED 0x40   // green paper, black ink - filled portion (matches VGMPLAY.WMF's WC_COLOR(WC_GREEN, WC_BLACK))
#define ATTR_BAR_EMPTY  0x07   // black paper, white ink - unfilled portion

void xm_draw_stats_labels()
{
  u8 i;

  wc_prsrw(&win_xm, "Pattern:#", ROW_STATS, 1, 9);
  wc_prsrw(&win_xm, "  Row:#", ROW_STATS, 12, 7);
  wc_prsrw(&win_xm, "  BPM:", ROW_STATS, 21, 6);

  wc_prsrw(&win_xm, "Time:", ROW_TIME, 1, 5);
  wc_prsrw(&win_xm, " / ", ROW_TIME, 12, 3);

  for (i = 0; i < BAR_WIDTH; i++)
    barbuf[i] = ' ';
  wc_prsrw(&win_xm, barbuf, ROW_BAR, BAR_X, BAR_WIDTH);

  bar_attr_ofs = (wc_gadrw(&win_xm, ROW_BAR, BAR_X) & 0x3FFF) | 0x0080;

  for (i = 0; i < BAR_WIDTH; i++)
    *(volatile u8*)(0xC000 + bar_attr_ofs + i) = ATTR_BAR_EMPTY;
}

void draw_progress_bar(u32 samples, u32 total)
{
  u16 filled, i;

  if (total)
  {
    filled = (u16)(((u32)samples * BAR_WIDTH) / total);
    if (filled > BAR_WIDTH)
      filled = BAR_WIDTH;
  }
  else
    filled = 0;   // total length unknown (measurement timed out) - show empty

  for (i = 0; i < BAR_WIDTH; i++)
    *(volatile u8*)(0xC000 + bar_attr_ofs + i) = (i < filled) ? ATTR_BAR_FILLED : ATTR_BAR_EMPTY;
}

void xm_update_info()
{
  u8 pattern, row, status;
  u16 bpm;
  u32 samples;

  esp_wr_reg8(ESP_REG_OBJ_HANDLE, xm_handle);
  esp_cmd(ESP_CMD_TRACK_GET_INFO);
  esp_wait_busy(50);   // 1s - a plain info read should be near-instant

  // TRACK_GET_INFO already writes ESP_REG_TRACK_STATUS (same register
  // TRACK_GET_STATE reports), so no separate command is needed to catch the
  // PLAYING->STOPPED transition once the loop-count limit is reached.
  status = esp_rd_reg8(ESP_REG_TRACK_STATUS);
  if (last_track_status == TRACK_OBJ_ST_PLAYING && status == TRACK_OBJ_ST_STOPPED)
  {
    esp_cmd(ESP_CMD_KILL_OBJECTS);
    esp_wait_busy(100);
    wc_rresb(&win_xm);
    wc_exit(WC_NEXT_FILE);
  }
  last_track_status = status;

  pattern = esp_rd_reg8(ESP_REG_TRACK_PATTERN);
  row     = esp_rd_reg8(ESP_REG_TRACK_ROW);
  esp_rd_regs(ESP_REG_TRACK_BPM, &bpm, 2);
  samples = esp_rd_reg32(ESP_REG_TRACK_SAMPLES);

  if (!total_samples)
    total_samples = esp_rd_reg32(ESP_REG_TRACK_TOTAL_SAMPLES);

  put_hex2(hexbuf, pattern);
  wc_prsrw_attr(&win_xm, hexbuf, ROW_STATS, 10, 2, ATTR_VALUE);

  put_hex2(hexbuf, row);
  wc_prsrw_attr(&win_xm, hexbuf, ROW_STATS, 19, 2, ATTR_VALUE);

  put_dec3(decbuf, bpm);
  wc_prsrw_attr(&win_xm, decbuf, ROW_STATS, 27, 3, ATTR_VALUE);

  put_time(timebuf, samples / 44100UL);
  wc_prsrw_attr(&win_xm, timebuf, ROW_TIME, 7, 5, ATTR_VALUE);

  put_time(timebuf, total_samples / 44100UL);
  wc_prsrw_attr(&win_xm, timebuf, ROW_TIME, 15, 5, ATTR_VALUE);

  draw_progress_bar(samples, total_samples);

}

void main_start()
{
  u8 frame_ctr;

  copy_file_name();

  // Open the window before anything esp32-related runs, including the
  // detection check - errors go into "Status:" on this same window (see
  // error_esp() etc.) rather than a separate popup, and a big file's
  // transfer in play_xm() can take a noticeable while, so nothing on
  // screen during either would read as a hung interface. This used to be
  // deferred until after play_xm() succeeded, because opening a window
  // before esp32 activity used to corrupt the transfer - that was tied to
  // our old hand-rolled PRSRW/PRIAT wrappers, not to window timing itself,
  // and no longer applies now that we're on the real wc_api library
  // (see project memory).
  memcpy(&win_xm, &win_xm_tpl, sizeof(win_xm));
  win_xm.x_pos = wc_center(wc_screen_width(), win_xm.x_size);
  win_xm.y_pos = wc_center(*(u8*)_HEI, win_xm.y_size);

  // GEDPL must run before ANY other WC API call - plugins/READ_ME.TXT is
  // explicit that the screen can be in an arbitrary state on entry ("!при
  // запуске плагина надо вызывать GEDPL... т.к. при входе в плагин может
  // быть любой экран!"), so wc_key_wait_release() (see wc_api.c's comment -
  // debounces the Enter/F3 that launched this plugin, so the main loop's
  // wc_key_enter() check below doesn't immediately treat it as a fresh
  // keypress) goes right after it, not before.
  wc_gedpl();
  wc_key_wait_release();
  wc_prwow(&win_xm);
  xm_draw_static_labels();
  xm_set_status("Loading, please wait...");

  if (state_esp == 0xFF)
    state_esp = esp_init() ? 1 : 2;

  if (state_esp != 1)
  {
    error_esp();
    return;
  }

  total_samples = 0;

  if (!play_xm())
  {
    if (last_esp_status == ESP_ERR_OUT_OF_MEMORY)
      error_oom();
    else
      error_playback();
    return;
  }

  xm_set_status("Playing");
  xm_draw_stats_labels();
  last_track_status = TRACK_OBJ_ST_PLAYING;
  xm_update_info();

  frame_ctr = 0;

  // poll keys

  while (1)
  {
    __asm
      halt
    __endasm;

    if (++frame_ctr >= 10)   // ~5 updates/sec at 50Hz
    {
      frame_ctr = 0;
      xm_update_info();
    }

    if (wc_key_pgdn() || wc_key_enter())   // PgDn or Enter - unload and go to next file
      unload_and_exit(WC_NEXT_FILE);

    if (wc_key_pgup())   // PgUp - unload and go to previous file
      unload_and_exit(WC_PREV_FILE);

    if (wc_key_esc())   // Esc - unload and exit
      unload_and_exit(WC_EXIT);

    if (wc_key_space())   // Space - leave the track playing, just exit
      leave_playing_and_exit();
  }
}

// ------------------------------------------
void main()
{
  __asm
    ld (_ret_sp), sp
    ld (_call_type), a
    ld (_p_file_name), bc
    ex af, af
    ld (_file_ext), a
    ld (_filesize), hl
    ld (_filesize + 2), de
  __endasm;

  switch (call_type)
  {
    case WC_CALL_EXT:
      main_start();
    break;

    case WC_CALL_MENU:
      about();
    break;

    default:
      wc_exit(WC_EXIT);
  }
}
