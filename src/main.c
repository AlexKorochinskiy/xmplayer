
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
// object), and SDCC 4.6.0's more aggressive optimizer actually exploits it:
// it folds `state_esp != 1` to a compile-time-constant `true` (since the
// const's initializer is 0), permanently ignoring the "write" - which is
// exactly why esp32 detection always failed after the 4.0.0->4.6.0 bump.
// Plain (non-const) global; BSS zero-init already makes it start at 0.
u8 state_esp;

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
const WC_TX_WINDOW err_no_esp =
{
  /* window with header and text   */  WC_WIND_HDR_TXT,
  /* cursor color mask             */  0,
  /* X,Y (position)                */  24, 10,
  /* W,H (size)                    */  32, 5,
  /* paper/ink (window color)      */  0x2F,
  /* -reserved-                    */  0,
  /* window restore buffer address */  0,
  /* separators                    */  0, 0,
  /* header text                   */  "\x0E" " Error! ",
  /* footer text                   */  "",
  /* window text                   */  "\x0E\x0C\x01" "No ESP32 detected!",
};

const WC_TX_WINDOW err_out_of_mem =
{
  /* window with header and text   */  WC_WIND_HDR_TXT,
  /* cursor color mask             */  0,
  /* X,Y (position)                */  255, 255,
  /* W,H (size)                    */  32, 5,
  /* paper/ink (window color)      */  0x2F,
  /* -reserved-                    */  0,
  /* window restore buffer address */  0,
  /* separators                    */  0, 0,
  /* header text                   */  "\x0E" " Error! ",
  /* footer text                   */  "",
  /* window text                   */  "\x0E\x0C\x01" "Out of memory (file too big)",
};

const WC_TX_WINDOW err_playback =
{
  /* window with header and text   */  WC_WIND_HDR_TXT,
  /* cursor color mask             */  0,
  /* X,Y (position)                */  255, 255,
  /* W,H (size)                    */  32, 5,
  /* paper/ink (window color)      */  0x2F,
  /* -reserved-                    */  0,
  /* window restore buffer address */  0,
  /* separators                    */  0, 0,
  /* header text                   */  "\x0E" " Error! ",
  /* footer text                   */  "",
  /* window text                   */  "\x0E\x0C\x01" "Playback error (bad file?)",
};

// STEP 1 of the gradual reintroduction: bigger, fixed position (not
// auto-center) - no wc_prsrw() calls yet, still just static wnd_txt like
// before. This exact size/position was already confirmed stable on its own
// earlier (before wc_prsrw/live-info were layered on top).
const WC_TX_WINDOW win_xm =
{
  /* window with header and text + shadow (0x80) */  WC_WIND_HDR_TXT | 0x80,
  /* cursor color mask             */  0,
  /* X,Y (position)                */  25, 10,
  /* W,H (size)                    */  40, 11,
  /* paper/ink (window color)      */  0x4F,
  /* -reserved-                    */  0,
  /* window restore buffer address */  0,
  /* separators                    */  0, 0,
  /* header text                   */  "\x0E" " XM/XMZ/S3M Player ",
  /* footer text                   */  "",
  /* window text                   */  "\x0E\x0C\x01" "Playing..."
};

const WC_TX_WINDOW win_about =
{
  /* window with header and text   */  WC_WIND_HDR_TXT,
  /* cursor color mask             */  0,
  /* X,Y (position)                */  22, 10,
  /* W,H (size)                    */  36, 5,
  /* paper/ink (window color)      */  0x4F,
  /* -reserved-                    */  0,
  /* window restore buffer address */  0,
  /* separators                    */  0, 0,
  /* header text                   */  "\x0E" " About ",
  /* footer text                   */  "",
  /* window text                   */  "\x0E\x0C\x01" "XM Player v1.0"
};

bool esp_init()
{
  esp_cmd(ESP_CMD_NOP);
  esp_rd_end();
  esp_wr_end();

  // +++ detect

  return true;
}

// Returns false on ESP_ERR_OUT_OF_MEMORY (e.g. file too large for the esp32
// to allocate) so the caller can show an error instead of silently failing.
bool play_xm()
{
  esp_cmd(ESP_CMD_TRACK_STOP);
  esp_wait_busy(10000);
  esp_cmd(ESP_CMD_KILL_OBJECTS);
  esp_wait_busy(10000);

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
    esp_wait_status(ESP_ST_DATA_M2S, 2000);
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
    esp_wait_busy(10000);

    last_esp_status = esp_rd_reg8(ESP_REG_STATUS);
    if (last_esp_status != ESP_ST_READY)
      return false;
  }

  esp_cmd(ESP_CMD_TRACK_INIT);
  esp_wait_busy(10000);

  last_esp_status = esp_rd_reg8(ESP_REG_STATUS);
  if (last_esp_status != ESP_ST_READY)
    return false;

  esp_cmd(ESP_CMD_TRACK_PLAY);
  esp_wait_busy(10000);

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

void about()
{
  wc_prwow(&win_about);
  wait_esc_key();
  wc_rresb(&win_about);
  wc_exit(WC_EXIT);
}

void error_esp()
{
  wc_prwow(&err_no_esp);
  wait_esc_key();
  wc_rresb(&err_no_esp);
  wc_exit(WC_EXIT);
}

void error_oom()
{
  wc_prwow(&err_out_of_mem);
  wait_frames(50);   // show the error for ~1 second (50Hz), then auto-advance
  wc_rresb(&err_out_of_mem);
  wc_exit(WC_NEXT_FILE);
}

void error_playback()
{
  wc_prwow(&err_playback);
  wait_frames(50);   // show the error for ~1 second (50Hz), then auto-advance
  wc_rresb(&err_playback);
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
#define ROW_FILE 1
#define ATTR_CAPTION 0x45   // cyan ink - "File:" caption

void xm_draw_static_labels()
{
  wc_prsrw_attr(&win_xm, "File:", ROW_FILE, 1, 5, ATTR_CAPTION);
  wc_prsrw(&win_xm, file_name, ROW_FILE, 7, strlen(file_name));
}

// --- Live status display (STEP 3, no coloring - plain wc_prsrw only) -----
#define ROW_STATS 3
#define ROW_TIME  5
#define ROW_BAR   6
#define BAR_X     1
#define BAR_WIDTH 34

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

void xm_draw_stats_labels()
{
  wc_prsrw(&win_xm, "Pattern:#", ROW_STATS, 1, 9);
  wc_prsrw(&win_xm, "  Row:#", ROW_STATS, 12, 7);
  wc_prsrw(&win_xm, "  BPM:", ROW_STATS, 21, 6);

  wc_prsrw(&win_xm, "Time:", ROW_TIME, 1, 5);
  wc_prsrw(&win_xm, " / ", ROW_TIME, 12, 3);
}

// wc_prsrw()'s text pointer MUST be in #8000-#BFFF (our own code/data
// window) - but this plugin runs on WC's OWN stack, which lives in a
// DIFFERENT window (#4000-#7FFF, per plugins/READ_ME.TXT: "стек... в Win 1
// #4000-#7FFF"). Local (stack-allocated) char buffers passed to wc_prsrw()
// are therefore in the WRONG memory window entirely - this is almost
// certainly why xm_draw_static_labels() (string literal + a global array,
// both correctly in #8000-#BFFF) worked, while xm_update_info()'s hexbuf/
// decbuf/timebuf (local variables, silently on WC's stack) corrupted the
// screen. Made static (i.e. real globals in our own DATA segment) to fix.
static char hexbuf[2];
static char decbuf[3];
static char timebuf[5];

void xm_update_info()
{
  u8 pattern, row;
  u16 bpm;
  u32 samples;

  esp_wr_reg8(ESP_REG_OBJ_HANDLE, xm_handle);
  esp_cmd(ESP_CMD_TRACK_GET_INFO);
  esp_wait_busy(2000);

  pattern = esp_rd_reg8(ESP_REG_TRACK_PATTERN);
  row     = esp_rd_reg8(ESP_REG_TRACK_ROW);
  esp_rd_regs(ESP_REG_TRACK_BPM, &bpm, 2);
  samples = esp_rd_reg32(ESP_REG_TRACK_SAMPLES);

  if (!total_samples)
    total_samples = esp_rd_reg32(ESP_REG_TRACK_TOTAL_SAMPLES);

  put_hex2(hexbuf, pattern);
  wc_prsrw(&win_xm, hexbuf, ROW_STATS, 10, 2);

  put_hex2(hexbuf, row);
  wc_prsrw(&win_xm, hexbuf, ROW_STATS, 19, 2);

  put_dec3(decbuf, bpm);
  wc_prsrw(&win_xm, decbuf, ROW_STATS, 27, 3);

  put_time(timebuf, samples / 44100UL);
  wc_prsrw(&win_xm, timebuf, ROW_TIME, 7, 5);

  put_time(timebuf, total_samples / 44100UL);
  wc_prsrw(&win_xm, timebuf, ROW_TIME, 15, 5);

  // Progress bar skipped for now per user request - reintroduce as its own
  // separate step once Pattern/Row/BPM/Time are confirmed stable.
}

void main_start()
{
  u8 frame_ctr;

  copy_file_name();

  if (!state_esp)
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

  // Draw the status window only AFTER play_xm() has already finished the
  // file transfer and issued TRACK_INIT/TRACK_PLAY - drawing a window
  // beforehand previously corrupted the esp32 transfer (see project memory).
  wc_prwow(&win_xm);
  xm_draw_static_labels();
  xm_draw_stats_labels();
  xm_update_info();   // single call for now - periodic re-calling is a separate step, once this is confirmed stable

  frame_ctr = 0;

  // poll keys
  while (1)
  {
    __asm
      halt
    __endasm;

    // DEBUG: periodic xm_update_info() disabled - isolating whether repeated
    // wc_prsrw() calls over time (not just one initial call) is what causes
    // the screen to fill with garbage after a while.
    // if (++frame_ctr >= 10)   // ~5 updates/sec at 50Hz
    // {
    //   frame_ctr = 0;
    //   xm_update_info();
    // }

    if (wc_key_pgdn())   // PgDn - unload and go to next file
    {
      esp_cmd(ESP_CMD_TRACK_STOP);
      esp_wait_busy(10000);
      esp_cmd(ESP_CMD_KILL_OBJECTS);
      esp_wait_busy(10000);
      wc_rresb(&win_xm);
      wc_exit(WC_NEXT_FILE);
    }

    if (wc_key_pgup())   // PgUp - unload and go to previous file
    {
      esp_cmd(ESP_CMD_TRACK_STOP);
      esp_wait_busy(10000);
      esp_cmd(ESP_CMD_KILL_OBJECTS);
      esp_wait_busy(10000);
      wc_rresb(&win_xm);
      wc_exit(WC_PREV_FILE);
    }

    if (wc_key_esc())   // Esc - unload and exit
    {
      esp_cmd(ESP_CMD_TRACK_STOP);
      esp_wait_busy(10000);
      esp_cmd(ESP_CMD_KILL_OBJECTS);
      esp_wait_busy(10000);
      wc_rresb(&win_xm);
      wc_exit(WC_EXIT);
    }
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
