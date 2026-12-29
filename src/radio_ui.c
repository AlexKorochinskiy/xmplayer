// Only uses the existing ESP audio API. No fetching/decoding on the Z80.
u8 radio_active;
u8 radio_attempt;
u16 radio_meta_seq;
WC_TX_WINDOW win_stations;
// Progress-bar text is unused in radio mode; share its display scratch space.
#define radio_text barbuf
#define RADIO_NO_TITLE "No track information"
#include "wifi.c"
#include "spectrum.c"
#include "volume.c"

void radio_field(const char *text, u8 row)
{
  u8 i = 0, width = row == ROW_BAR ? BODY_WIDTH : 36;
  while (*text && i < width) radio_text[i++] = *text++;
  while (i < width) radio_text[i++] = ' ';
  wc_prsrw_attr(&win_xm, radio_text, row, BODY_X, width, ATTR_VALUE);
}

// Modal selection does not stop the ESP or update the covered main window.
// Returns 255 on cancel; the highlighted row is not committed until Enter.
#define STATION_HINT "Up/Down PgUp/PgDn Enter:Play Esc:Back"
u8 radio_select()
{
  u8 selected = radio_index, top, i, n, dirty = 1, result;
  pl_cancelled = 0;
  memcpy(&win_stations, &win_xm_tpl, sizeof(win_stations));
  win_stations.x_size = 40;
  win_stations.y_size = 15;
  win_stations.x_pos = wc_center(wc_screen_width(), 40);
  win_stations.y_pos = wc_center(*(u8*)_HEI, 15);
  win_stations.hdr_txt = (u16 *)"\x0E Stations ";
  wc_key_wait_release();
  wc_prwow(&win_stations);
  // Keep one footer row; derive the length so Esc:Back is never truncated.
  wc_prsrw(&win_stations, STATION_HINT, 13,
           (40 - (sizeof(STATION_HINT) - 1)) / 2, sizeof(STATION_HINT) - 1);
  while (1)
  {
    if (dirty)
    {
      top = (selected / 10) * 10;
      for (i = 0; i < 10; ++i)
      {
        memset(radio_text, ' ', 37);
        n = top + i;
        if (n < pl_count)
        {
          radio_text[0] = n == radio_active ? '*' : ' ';
          put_dec3(radio_text + 1, n + 1);
          pl_get_title(n);
          if (pl_cancelled) break;
          memcpy(radio_text + 5, pl_pending, strlen(pl_pending));
          if (!pl_pending[0]) memcpy(radio_text + 5, "Station", 7);
        }
        wc_prsrw_attr(&win_stations, radio_text, i + 2, 1, 37,
                     n == selected ? 0x17 : 0x70);
      }
      if (pl_cancelled) { result = 255; break; }
      put_dec3(radio_text, pl_count);
      wc_prsrw(&win_stations, radio_text, 1, 1, 3);
      wc_prsrw(&win_stations, " stations", 1, 4, 9);
      dirty = 0;
    }
    __asm halt __endasm;
    if (wc_key_esc()) { result = 255; break; }
    if (wc_key_enter()) { result = selected; break; }
    if (wc_key_up()) { if (selected) --selected; dirty = 1; }
    else if (wc_key_down()) { if (selected + 1 < pl_count) ++selected; dirty = 1; }
    else if (wc_key_pgup()) { selected = selected > 10 ? selected - 10 : 0; dirty = 1; }
    else if (wc_key_pgdn())
    {
      selected = selected + 10 < pl_count ? selected + 10 : pl_count - 1;
      dirty = 1;
    }
    if (dirty) wc_key_wait_release();
  }
  wc_rresb(&win_stations);
  wc_key_wait_release();
  return result;
}

void radio_open()
{
  char *url;
  u16 len, wire;
  radio_failed = 1;
  radio_active = 255;
  radio_meta_seq = 256; // Force the first read, including sequence zero.
  radio_field(RADIO_NO_TITLE, ROW_BAR);
  if (!wifi_up()) return;
  esp_cmd(ESP_CMD_AUDIO_STOP);
  esp_wait_stream(ESP_ST_READY, 100);
  xm_set_status("Connecting...");
  wc_prsrw_attr(&win_xm, "00:00", ROW_TIME, TIME_VALUE_X, 5, ATTR_VALUE);
  radio_field(pl_get_title(radio_index), ROW_STATS);
  url = pl_get_url(radio_index, file_ext == EXT_PLS);
  if (!url) { xm_set_status("URL unavailable/cancelled"); return; }
  if (!pl_pending[0]) radio_field(url, ROW_STATS);
  len = strlen(url);
  // Include NUL; DMA can then pad the final transfer to four bytes safely.
  // SET_URL consumes DATA_SIZE, not the padding on the wire.
  memmove(pl_line, url, len + 1);
  wire = (len + 4) & ~3;
  memset(pl_line + len, 0, wire - len);
  esp_wr_reg32(ESP_REG_DATA_SIZE, len + 1);
  esp_cmd(ESP_CMD_SET_URL);
  last_esp_status = esp_wait_stream(ESP_ST_DATA_M2S, 100);
  if (last_esp_status != ESP_ST_DATA_M2S) goto error;
  esp_send_dma_raw((u16)pl_line, *(u8*)_PAGE2, 4, wire / 4);
  last_esp_status = esp_wait_stream(ESP_ST_READY, 100);
  if (last_esp_status != ESP_ST_READY) goto error;
  esp_wr_reg8(ESP_REG_AUDIO_FORMAT, AUDIO_FMT_AUTO);
  esp_cmd(ESP_CMD_AUDIO_URL);
  last_esp_status = esp_wait_stream(ESP_ST_READY, 250);
  if (last_esp_status != ESP_ST_READY) goto error;
  radio_failed = 0;
  radio_active = radio_index;
  volume_apply();
  return;
error:
  xm_set_status_code("Radio error", last_esp_status);
}

void radio_start(void)
{
  radio_attempt = 1;
  radio_open();
}

void radio_metadata()
{
  u8 seq = esp_rd_reg8(ESP_REG_AUDIO_META_SEQ), len, encoded;
  if (radio_meta_seq == seq) return;
  radio_meta_seq = seq;
  esp_wr_reg8(ESP_REG_AUDIO_PARAM, 0x81); // Title, request CP866 before byte clipping.
  esp_cmd(ESP_CMD_AUDIO_GET_META);
  if (esp_wait_stream(ESP_ST_READY, 50) != ESP_ST_READY) return;
  len = esp_rd_reg8(ESP_REG_STRING_SIZE);
  encoded = len & 0x80;
  len &= 0x7f;
  if (len > 56) len = 56;
  esp_rd_regs(ESP_REG_STRING_DATA, pl_line, len);
  pl_line[len] = 0;
  // Playlist scratch is idle between selections; conversion can shrink in place.
  if (!encoded) pl_display(pl_line, pl_line, BODY_WIDTH); // Legacy ESP: raw UTF-8.
  radio_field(pl_line[0] ? pl_line : RADIO_NO_TITLE, ROW_BAR);
}

void radio_update()
{
  u8 state, flags, error;
  u32 rate, played;
  if (radio_failed) return;
  esp_cmd(ESP_CMD_AUDIO_GET_STATE);
  if (esp_wait_stream(ESP_ST_READY, 50) != ESP_ST_READY) return;
  state = esp_rd_reg8(ESP_REG_AUDIO_STATE);
  flags = esp_rd_reg8(ESP_REG_AUDIO_FLAGS);
  error = esp_rd_reg8(ESP_REG_AUDIO_ERROR);
  played = esp_rd_reg32(ESP_REG_AUDIO_PLAYED);
  rate = esp_rd_reg32(ESP_REG_AUDIO_RATE);
  if (state == AUDIO_ST_ERROR)
  {
    if (error == ESP_ERR_AUDIO_NET && radio_attempt < 5)
    {
      ++radio_attempt;
      strcpy(status_code_buf, "Radio retry 2/5");
      status_code_buf[12] = '0' + radio_attempt;
      xm_set_status(status_code_buf);
      if (wifi_backoff()) { radio_open(); return; }
      xm_set_status("Radio cancelled");
      radio_failed = 1;
      return;
    }
    xm_set_status_code("Radio error", error);
    radio_failed = 1; // Remain selectable; never cycle failing URLs forever.
  }
  else xm_set_status(flags & AUDIO_FLAG_CONNECTING ? "Connecting..." :
                     state == AUDIO_ST_WAIT ? "Buffering..." :
                     state == AUDIO_ST_ENDED ? "Stream ended" :
                     state == AUDIO_ST_IDLE ? "Stopped" : "Playing radio");
  put_time(timebuf, rate ? played / rate : 0);
  wc_prsrw_attr(&win_xm, timebuf, ROW_TIME, TIME_VALUE_X, 5, ATTR_VALUE);
  if (state == AUDIO_ST_PLAY && !(flags & AUDIO_FLAG_CONNECTING)) radio_metadata();
}

void radio_main()
{
  u8 frame = 0, selected;
  radio_index = 0;
  radio_active = 255;
  radio_failed = 1;
  esp_cmd(ESP_CMD_TRACK_STOP);
  esp_wait_stream(ESP_ST_READY, 100);
  esp_cmd(ESP_CMD_KILL_OBJECTS);
  esp_wait_stream(ESP_ST_READY, 100);
  esp_cmd(ESP_CMD_AUDIO_STOP);
  esp_wait_stream(ESP_ST_READY, 100);
  if (!pl_index(file_ext == EXT_PLS))
  {
    if (pl_cancelled) unload_and_exit(WC_EXIT);
    xm_set_status("No HTTP(S) stations");
    wait_for_manual_exit();
    return;
  }
  wc_prsrw(&win_xm, "Time:", ROW_TIME, BODY_X, 5);
  wc_prsrw_attr(&win_xm, "00:00", ROW_TIME, TIME_VALUE_X, 5, ATTR_VALUE);
  radio_field(RADIO_NO_TITLE, ROW_BAR);
  // A single station needs no chooser; multiple stations remain explicit.
  selected = pl_count == 1 ? 0 : radio_select();
  if (selected != 255) { radio_index = selected; radio_start(); }
  else xm_set_status("Choose station: Tab");
  while (1)
  {
    __asm halt __endasm;
    wifi_idle();
    spectrum_update();
    if (++frame >= 10) { frame = 0; radio_update(); }
    if (wc_key_tab() && pl_count > 1)
    {
      selected = radio_select();
      if (selected != 255) { radio_index = selected; radio_start(); }
    }
    else if (wc_key_pgdn() || wc_key_enter())
    {
      radio_index = radio_index + 1 < pl_count ? radio_index + 1 : 0;
      wc_key_wait_release();
      radio_start();
    }
    else if (wc_key_pgup())
    {
      radio_index = radio_index ? radio_index - 1 : pl_count - 1;
      wc_key_wait_release();
      radio_start();
    }
    else if (wc_key_esc()) unload_and_exit(WC_EXIT);
    else if (wc_key_space()) leave_playing_and_exit();
    else volume_keys();
  }
}
