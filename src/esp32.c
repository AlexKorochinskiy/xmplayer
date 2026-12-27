
// Local, trimmed copy of ../lib/esp32/esp32.c - only the functions xmplay
// actually calls (esp_cmdd/esp_cmdp1/esp_cmdp/esp_send/esp_recv/esp_recv_dma/
// esp_wait_not_status are unused here). Vendored per-project instead of
// shared, same reasoning as the SDCC-version-per-project split in build.bat:
// keeps xmplay's dependency surface to exactly what it uses. Bodies are
// unchanged from the shared original and cross-checked against
// esp32/doc/esp32-spi-wifi.md (WR_REGS=0x01/RD_REGS=0x02/RD_DATA=0x04 match
// the doc exactly; W_END=0x07/R_END=0x08 aren't in that doc at all, but they
// come from the same esp_spi_defs.h shared with the ESP32 firmware, which is
// the authoritative source - the doc is just an older, partial write-up).

#define SPI_ESP_CS_ON  0x13
#define SPI_ESP_CS_OFF 0x03

u8 esp_wait_busy(u16 max_frames);
u8 esp_wait_stream(u8 wanted, u16 max_frames);

void esp_cmd(u8 cmd)
{
  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_WR_REGS;
  SPI_DATA = ESP_REG_COMMAND;
  SPI_DATA;                 // dummy
  SPI_DATA = cmd;           // Command
  SPI_DATA = ESP_ST_IDLE;   // Reset status
  SPI_CTRL = SPI_ESP_CS_OFF;
}

u8 esp_rd_reg8(u8 reg)
{
  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_RD_REGS;
  SPI_DATA = reg;
  SPI_DATA;                 // dummy
  SPI_DATA;                 // dummy
  u8 rc = SPI_DATA;
  SPI_CTRL = SPI_ESP_CS_OFF;

  return rc;
}

u32 esp_rd_reg32(u8 reg)
{
  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_RD_REGS;
  SPI_DATA = reg;
  SPI_DATA;                 // dummy
  SPI_DATA;                 // dummy
  u32 rc = SPI_DATA;
  rc |= (u32)SPI_DATA << 8;
  rc |= (u32)SPI_DATA << 16;
  rc |= (u32)SPI_DATA << 24;
  SPI_CTRL = SPI_ESP_CS_OFF;

  return rc;
}

void esp_rd_regs(u8 reg, void *data, u8 size)
{
  u8 *d = (u8*)data;

  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_RD_REGS;
  SPI_DATA = reg;
  SPI_DATA;                 // dummy
  SPI_DATA;                 // dummy
  while (size--) *d++ = SPI_DATA;
  SPI_CTRL = SPI_ESP_CS_OFF;
}

void esp_wr_reg8(u8 reg, u8 data)
{
  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_WR_REGS;
  SPI_DATA = reg;
  SPI_DATA;                 // dummy
  SPI_DATA = data;
  SPI_CTRL = SPI_ESP_CS_OFF;
}

void esp_wr_reg32(u8 reg, u32 data)
{
  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_WR_REGS;
  SPI_DATA = reg;
  SPI_DATA;                 // dummy
  SPI_DATA = (u8)data;
  SPI_DATA = (u8)(data >> 8);
  SPI_DATA = (u8)(data >> 16);
  SPI_DATA = (u8)(data >> 24);
  SPI_CTRL = SPI_ESP_CS_OFF;
}

void esp_wr_end()
{
  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_W_END;
  SPI_DATA;                 // dummy
  SPI_CTRL = SPI_ESP_CS_OFF;
}

void esp_send_dma_raw(u16 a, u8 p, u16 l, u16 n)
{

  TS_DMASADDRL = (u8)a;
  TS_DMASADDRH = (u8)((u16)a >> 8);
  TS_DMASADDRX = p;
  TS_DMALEN = (u8)((l >> 1) - 1);
  TS_DMANUM = (u8)(n - 1);

  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_WR_DATA;
  SPI_DATA;                     // dummy
  SPI_DATA;                     // dummy
  TS_DMACTR = TS_DMA_RAM_SPI;
  while (TS_DMASTATUS & 0x80);
  SPI_CTRL = SPI_ESP_CS_OFF;

  esp_wr_end();
}

// esp_cmd resets STATUS to IDLE. Do not require observing the transient BUSY:
// a short command may finish between polls. After W_END, DATA_M2S is stale
// until the RX callback has consumed the buffer, so it is not completion.
u8 esp_wait_stream(u8 wanted, u16 max_frames)
{
  u16 start = *(u16*)_TMN;
  u8 status;
  do
  {
    status = esp_rd_reg8(ESP_REG_STATUS);
    if (status == wanted || status >= 0x80) return status;
  } while ((u16)(*(u16*)_TMN - start) < max_frames);
  return ESP_ERR_INV_STATE;
}

void esp_rd_end()
{
  SPI_CTRL = SPI_ESP_CS_ON;
  SPI_DATA = ESP_SPI_CMD_R_END;
  SPI_DATA;                 // dummy
  SPI_CTRL = SPI_ESP_CS_OFF;
}

// esp_cmd() now writes IDLE along with the command. READY (or an error)
// therefore belongs to this request. Requiring an observable BUSY would
// stall every fast info request for a full timeout and freeze the analyzer.
u8 esp_wait_busy(u16 max_frames)
{
  return esp_wait_stream(ESP_ST_READY, max_frames) == ESP_ST_READY;
}
