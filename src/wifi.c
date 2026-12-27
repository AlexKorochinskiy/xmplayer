// ZIFI settings always come from physical SD/Z-Controller, not the panel's
// device. Stream 0 preserves the playlist; stream 1 is temporary SD access.
u8 wifi_pending;

u8 wifi_idle(void)
{
  u8 s;
  if (!wifi_pending) return 1;
  s = esp_rd_reg8(ESP_REG_STATUS);
  if (s == ESP_ST_BUSY || s == ESP_ST_IDLE) return 0;
  wifi_pending = 0;
  return 1;
}

u8 wifi_string(u8 cmd, const char *value)
{
  u8 i, len = strlen(value);
  esp_wr_reg8(ESP_REG_STRING_SIZE, len);
  for (i = 0; i < len; ++i) esp_wr_reg8(ESP_REG_STRING_DATA + i, value[i]);
  esp_cmd(cmd);
  return esp_wait_stream(ESP_ST_READY, 100) == ESP_ST_READY;
}

u8 wifi_config(void)
{
  u32 size;
  char *line, *end, *ssid = 0, *password = 0;
  const char *error = "SD mount error";
  u8 ok = 0, status;
  wc_stream_bc(0xFE, 0xFFFF); // clone panel into 0/1; 0 remains the playlist
  if (wc_stream_bc(1, 0x0000)) goto done; // SD device 0, partition 0
  // ROOT is a directory assignment, not an operation returning an error:
  // MD20 L6011_209 -> CORE32 GLSTCAT leaves A=0xFF on success.
  wc_stream_bc(0xFF, 0xFFFF);
  error = "SD: no /ZIFI";
  pl_sector[0] = 0x10;
  strcpy((char *)pl_sector + 1, "ZIFI");
  if (!wc_fentry((u16)pl_sector)) goto done;
  wc_gdir();
  error = "SD: no ZIFI.INI";
  pl_sector[0] = 0;
  strcpy((char *)pl_sector + 1, "ZIFI.INI");
  if (!wc_fentry((u16)pl_sector)) goto done;
  wc_tentry((u16)pl_sector);
  memcpy(&size, pl_sector + 28, 4);
  error = "INI size invalid";
  if (!size || size > 1023) goto done;
  wc_gfile();
  memset(pl_line, 0, 1024);
  error = "INI read error";
  status = wc_load512((u16)pl_line, ((u16)size + 511) >> 9);
  if (status && status != 0x0F) goto done; // WC_EOF is a valid final read
  pl_line[(u16)size] = 0;
  error = "INI keys invalid";
  line = pl_line;
  if ((u8)line[0] == 0xEF && (u8)line[1] == 0xBB && (u8)line[2] == 0xBF) line += 3;
  while (*line)
  {
    end = line;
    while (*end && *end != '\r' && *end != '\n') ++end;
    if (*end) *end++ = 0;
    while (*line == ' ' || *line == '\t') ++line;
    if (pl_prefix(line, "ssid:"))
    {
      if (ssid) goto done;
      ssid = line + 5;
      while (*ssid == ' ' || *ssid == '\t') ++ssid;
    }
    else if (pl_prefix(line, "password:"))
    {
      if (password) goto done;
      password = line + 9;
      while (*password == ' ' || *password == '\t') ++password;
    }
    line = end;
  }
  if (!ssid || !password || !*ssid || strlen(ssid) > 32 || strlen(password) > 61) goto done;
  error = "WiFi setup error";
  ok = wifi_string(ESP_CMD_SET_AP_NAME, ssid) && wifi_string(ESP_CMD_SET_AP_PWD, password);
done:
  memset(pl_line, 0, 1024); // never retain or display credentials
  memset(pl_sector, 0, 512);
  wc_stream_bc(0, 0xFFFF); // restore playlist stream even on failure
  if (!ok) xm_set_status_attr(error, ATTR_ERROR);
  return ok;
}

u8 wifi_backoff(void)
{
  u16 start = *(volatile u16*)_TMN;
  xm_set_status("Retry pause: 1 sec (Esc)");
  while ((u16)(*(volatile u16*)_TMN - start) < 50)
  {
    if (wc_key_esc()) return 0;
    __asm ei
      halt __endasm;
  }
  return 1;
}

u8 wifi_up(void)
{
  u8 attempt, status;
  if (!wifi_idle()) { xm_set_status("ESP still connecting"); return 0; }
  esp_cmd(ESP_CMD_GET_NETSTATE);
  if (esp_wait_stream(ESP_ST_READY, 100) != ESP_ST_READY)
  { xm_set_status("WiFi API unavailable"); return 0; }
  if (esp_rd_reg8(ESP_REG_NETSTATE) == 2) return 1;
  if (!wifi_config()) return 0;
  for (attempt = 0; attempt < 5; ++attempt)
  {
    if (wc_key_esc()) goto cancelled;
    strcpy(status_code_buf, "WiFi connecting 1/5");
    status_code_buf[16] += attempt;
    xm_set_status(status_code_buf);
    esp_cmd(ESP_CMD_AP_CONNECT);
    wifi_pending = 1;
    status = esp_wait_stream(ESP_ST_READY, 1500);
    // Do not overwrite a request that is still running after the deadline.
    if (!wifi_idle()) { xm_set_status("WiFi command timeout"); return 0; }
    if (wc_key_esc()) goto cancelled;
    if (status == ESP_ST_READY)
    {
      esp_cmd(ESP_CMD_GET_NETSTATE);
      if (esp_wait_stream(ESP_ST_READY, 100) == ESP_ST_READY &&
          esp_rd_reg8(ESP_REG_NETSTATE) == 2) return 1;
    }
    if (attempt != 4 && !wifi_backoff()) goto cancelled;
  }
  xm_set_status_code("WiFi failed 5/5", status);
  return 0;
cancelled:
  xm_set_status("WiFi cancelled");
  return 0;
}
