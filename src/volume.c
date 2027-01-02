u8 volume_atten;
u8 volume_available;
u8 volume_dirty;

// Copy the small settings overlay from plugin page 1 into the idle upload
// buffer. WC may remap C000 during file calls, so execute it in page 2.
// Only called before playback starts or after the playback UI loop ends.
u8 volume_io(u8 save) __naked
{
  save;
  __asm
    push ix
    push af
    ld bc,#0x13af
    in a,(c)
    push af
    ld a,#1
    ex af,af
    ld a,#0
    call #0x6006
    ld hl,#0xc000
    ld de,#_fs_buf
    ld bc,#1152
    ldir
    pop de
    pop af
    push de
    call _fs_buf
    ld e,a
    pop af
    ld (#0x6003),a
    ld bc,#0x13af
    out (c),a
    ld a,e
    pop ix
    ret
  __endasm;
}

void volume_finish(void)
{
  if (volume_dirty) volume_io(1);
}

void volume_draw(void)
{
  u8 i, bars;
  if (!volume_available)
  { wc_prsrw(&win_xm, "Volume: ESP update needed             ", 19, BODY_X, 37); return; }
  memcpy(vis_buf, "Vol: [..........] -000dB  +/- Up/Down  ", 37);
  bars = volume_atten >= 80 ? 0 : 10 - volume_atten / 8;
  for (i = 0; i < 10; ++i) vis_buf[6+i] = i < bars ? 0xDB : 0xB0;
  put_dec3(vis_buf+19, volume_atten >> 1);
  if (volume_atten == 254) memcpy(vis_buf+18, " Mute ", 6);
  wc_prsrw_attr(&win_xm, vis_buf, 19, BODY_X, 37, ATTR_VALUE);
}

void volume_init(void)
{
  volume_io(0);
  volume_available = 1;
  volume_draw();
}

void volume_apply(void)
{
  u8 status;
  if (wifi_pending || !volume_available) return;
  if (!radio_mode) esp_wr_reg8(ESP_REG_OBJ_HANDLE, xm_handle);
  esp_wr_reg8(radio_mode ? ESP_REG_AUDIO_PARAM : ESP_REG_TRACK_ATTEN, volume_atten);
  esp_cmd(radio_mode ? ESP_CMD_AUDIO_VOLUME : ESP_CMD_TRACK_SET_VOLUME);
  status = esp_wait_stream(ESP_ST_READY, 100);
  if (status != ESP_ST_READY) volume_available = 0;
  volume_draw();
}

void volume_keys(void)
{
  u8 key, up = wc_key_up(), down = wc_key_down();
  if (!up && !down)
  {
    key = wc_kbscn(0);
    up = key == '+' || key == '=';
    down = key == '-';
  }
  if (!up && !down) return;
  if (!wifi_pending && volume_available)
  {
    if (up) volume_atten = volume_atten >= 4 ? volume_atten - 4 : 0;
    else volume_atten = volume_atten <= 250 ? volume_atten + 4 : 254;
    volume_apply();
    if (volume_available) volume_dirty = 1;
  }
  wc_key_wait_release();
}
