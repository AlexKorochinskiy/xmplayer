// Glyphs and ballistic behaviour adapted from andykarpov/espplay-wmf,
// src/vis.asm (MIT, Copyright (c) 2026 Andy Karpov). See THIRD_PARTY_NOTICES.
// Keep one empty row after the progress bar; the L/R meters sit below spectrum.
#define VIS_ROW (ROW_BAR + 2)
#define VIS_METER_ROW (VIS_ROW + 6)
u8 vis_available, vis_patched, vis_frame;
u8 vis_raw[20], vis_level[16], vis_peak[16], vis_hold[16];
u8 vis_meter[2], vis_meter_peak[2], vis_meter_hold[2];
u8 vis_font_save[40];
#define vis_buf ui_text
const u8 vis_glyphs[40] = {
  0,0,0,0,255,0,255,0, 255,0,255,0,255,0,255,0,
  255,255,0,0,0,0,0,0, 0,0,0,0,255,255,0,0,
  255,255,0,0,255,0,255,0
};
const u8 vis_colors[4] = {0x7A,0x7E,0x7C,0x74};

void spectrum_font(u8 install)
{
  u8 page;
  __asm di __endasm;
  page = TS_PAGE3;
  TS_PAGE3 = 1;
  if (install) memcpy(vis_font_save, (const void*)0xC008, 40);
  memcpy((void*)0xC008, install ? vis_glyphs : vis_font_save, 40);
  TS_PAGE3 = page;
  __asm ei __endasm;
  vis_patched = install;
}

void spectrum_restore(void)
{
  if (vis_patched) spectrum_font(0);
}

void spectrum_reset(void)
{
  memset(vis_level, 0, 16);
  memset(vis_peak, 0, 16);
  memset(vis_hold, 0, 16);
  memset(vis_meter, 0, 2);
  memset(vis_meter_peak, 0, 2);
  memset(vis_meter_hold, 0, 2);
  vis_frame = 0;
}

void spectrum_labels(void)
{
  wc_prsrw(&win_xm, "L", VIS_METER_ROW, BODY_X, 1);
  wc_prsrw(&win_xm, "R", VIS_METER_ROW+1, BODY_X, 1);
  wc_prsrw(&win_xm, "40Hz                 Spectrum             16kHz", VIS_ROW+4, BODY_X, BODY_WIDTH);
}

void spectrum_init(void)
{
  vis_available = 1;
  spectrum_reset();
  spectrum_font(1);
  spectrum_labels();
}

void spectrum_clear(void)
{
  u8 row;
  memset(vis_buf, ' ', BODY_WIDTH);
  for (row = VIS_ROW; row <= VIS_METER_ROW+1; ++row)
    wc_prsrw_attr(&win_xm, vis_buf, row, BODY_X, BODY_WIDTH, 0x70);
}

// Two vertical levels per cell, including a detached upper/lower cap and
// a half-height column with its cap above. Never use '-' for a peak.
u8 spectrum_glyph(u8 level, u8 peak, u8 floor)
{
  u8 glyph = level >= floor + 2 ? 2 : level == floor + 1 ? 1 : ' ';
  if (peak > level && peak > floor && peak <= floor + 2)
    return peak == floor + 1 ? 4 : glyph == 1 ? 5 : 3;
  return glyph;
}

void spectrum_meters(void)
{
  u8 ch, i, v, peak, fill;
  for (ch = 0; ch < 2; ++ch)
  {
    v = vis_raw[16 + ch] >> 1;
    v = v < 14 ? 0 : v > 60 ? 46 : v - 14;
    peak = vis_meter[ch] > 2 ? vis_meter[ch] - 2 : 0;
    vis_meter[ch] = v > peak ? v : peak;
    v = vis_meter[ch];
    if (v >= vis_meter_peak[ch] || !vis_meter_hold[ch])
    { vis_meter_peak[ch] = v; vis_meter_hold[ch] = 50; }
    else --vis_meter_hold[ch];
    // Expand 46 dB to 35 cells with half-cell rounding; avoid a large divide
    // helper in the single-page plugin. Full scale must fill the final cell.
    fill = v + ((v+1) >> 1);
    if (v == 46) ++fill;
    for (i = 0; i < 35; ++i)
      vis_buf[i] = fill >= i*2+2 ? 0xDB : fill == i*2+1 ? 0xDD : ' ';
    wc_prsrw_attr(&win_xm, vis_buf, VIS_METER_ROW+ch, BODY_X+3, 24, 0x74);
    wc_prsrw_attr(&win_xm, vis_buf+24, VIS_METER_ROW+ch, BODY_X+27, 8, 0x7E);
    wc_prsrw_attr(&win_xm, vis_buf+32, VIS_METER_ROW+ch, BODY_X+35, 3, 0x72);
    memcpy(vis_buf, " -infdB", 7);
    peak = vis_meter_peak[ch];
    if (peak)
    {
      peak = 46 - peak;
      memcpy(vis_buf, " -00dB ", 7);
      vis_buf[2] = '0' + peak / 10;
      vis_buf[3] = '0' + peak % 10;
    }
    wc_prsrw_attr(&win_xm, vis_buf, VIS_METER_ROW+ch, BODY_X+BODY_WIDTH-7, 7, ATTR_VALUE);
  }
}

void spectrum_update(void)
{
  u8 i, row, level, mask, glyph, status;
  if (!vis_available || wifi_pending) return;
  esp_cmd(ESP_CMD_AUDIO_GET_VIS);
  status = esp_wait_stream(ESP_ST_READY, 10);
  if (status != ESP_ST_READY)
  {
    if (status == ESP_ERR_INV_COMMAND)
    {
      vis_available = 0;
      spectrum_clear();
      wc_prsrw(&win_xm, "Spectrum: ESP update needed", VIS_ROW+1, 12, 27);
    }
    return;
  }
  esp_rd_regs(ESP_REG_VIS_BANDS, vis_raw, 20);
  if (!(vis_raw[18] & AUDIO_VIS_FLAG_VALID)) return;
  ++vis_frame;
  for (i = 0; i < 16; ++i)
  {
    level = vis_raw[i] < 30 ? 0 : (vis_raw[i] - 30) / 12 + 1;
    if (level > 8) level = 8;
    mask = vis_level[i] >= 6 ? 0 : vis_level[i] >= 3 ? 1 : 3;
    if (vis_level[i] <= level) vis_level[i] = level;
    else if (!(vis_frame & mask)) --vis_level[i];
    if (vis_level[i] >= vis_peak[i])
    { vis_peak[i] = vis_level[i]; vis_hold[i] = 25; }
    else if (vis_hold[i]) --vis_hold[i];
    else if (!(vis_frame & 3) && vis_peak[i]) --vis_peak[i];
  }
  for (row = 0; row < 4; ++row)
  {
    for (i = 0; i < 16; ++i)
    {
      glyph = spectrum_glyph(vis_level[i], vis_peak[i], (3-row)*2);
      vis_buf[i*3] = vis_buf[i*3+1] = glyph;
      vis_buf[i*3+2] = ' ';
    }
    wc_prsrw_attr(&win_xm, vis_buf, row+VIS_ROW, BODY_X, BODY_WIDTH, vis_colors[row]);
  }
  spectrum_meters();
}
