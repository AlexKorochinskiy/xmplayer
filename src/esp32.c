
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

// Plain single-phase "not busy" wait - for the one call site (esp_send_dma()
// below) where BUSY is genuinely never set for the awaited transition.
// Confirmed by reading the firmware (spi_slave.cpp's DREQ_DATA handler,
// reached via esp_wr_end() -> the low-level SPI W_END transaction, NOT
// esp_cmd()/the command() ISR dispatcher): it does the memcpy and jumps
// straight from DATA_M2S to READY, no BUSY in between. esp_wait_busy()'s
// two-phase "see BUSY first" logic is correct for actual commands (anything
// issued via esp_cmd(), which always sets BUSY before dispatching to
// xm_task/helper_task - see esp_wait_busy() below) but hangs here for its
// full timeout on every single chunk waiting for a BUSY that never appears -
// confirmed on hardware as "plays, but loading takes forever" after
// esp_wait_busy() was made two-phase project-wide.
u8 esp_wait_not_busy(u16 max_frames)
{
  u16 start = *(u16*)_TMN;

  while ((u16)(*(u16*)_TMN - start) < max_frames)
  {
    if (esp_rd_reg8(ESP_REG_STATUS) != ESP_ST_BUSY)
      return 1;
  }

  return 0;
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

void esp_send_dma(u16 a, u8 p, u16 l, u16 n)
{
  esp_send_dma_raw(a, p, l, n);
  esp_wait_stream(ESP_ST_READY, 100); // DATA_M2S is not a completed RX callback.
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

// Both wait against WC's own frame timer (_TMN, 0x6009 - a 16-bit counter
// incremented at 50Hz by WC's interrupt) instead of a raw SPI-poll
// iteration count. An iteration count isn't real time - it depends on the
// current Z80 clock, which xmplay doesn't control (WC's turbo setting
// could be anything when the plugin starts) - and an uncalibrated guess
// already caused one real bug (TRACK_INIT timing out early on heavier
// files, see main.c's esp_wait_ready() history/comment). Returns 1 if the
// awaited condition was seen within max_frames, 0 on timeout.
u8 esp_wait_status(u8 status, u16 max_frames)
{
  u16 start = *(u16*)_TMN;

  while ((u16)(*(u16*)_TMN - start) < max_frames)
  {
    if (esp_rd_reg8(ESP_REG_STATUS) == status)
      return 1;
  }

  return 0;
}

// A bare "status != BUSY" poll right after issuing a command can't tell
// "already finished" apart from "hasn't started yet": esp_cmd() doesn't
// touch ESP_REG_STATUS, so until the esp32's command() ISR gets around to
// setting BUSY for THIS command, the register still holds whatever the
// PREVIOUS command left there (typically READY) - and that stale READY
// satisfies "!= BUSY" just as well as a real completion does. Confirmed on
// real hardware via firmware-side timestamps (tbfire.xm, ESP_ERR_INV_XM_HANDLE
// on TRACK_PLAY): the esp32 recorded PLAY being rejected 1ms *before*
// TRACK_INIT even started processing - proving esp_wait_busy() had already
// returned "done" on TRACK_INIT's leftover-READY-from-WRITE_OBJECT, not on
// its actual completion. Fixed by requiring a genuine BUSY sighting first,
// so a "not busy" seen afterward is guaranteed to be THIS command's own
// completion. Every esp_wait_busy() call site in this plugin waits on an
// esp32 command that's handled by a background task (xm_task/helper_task),
// never resolved synchronously inside the ISR, so BUSY is always genuinely
// observable for at least one poll - this doesn't risk a regression on a
// command that completes "too fast to see".
u8 esp_wait_busy(u16 max_frames)
{
  u16 start = *(u16*)_TMN;

  // Phase 1: wait for the esp32 to actually start processing this command.
  while (esp_rd_reg8(ESP_REG_STATUS) != ESP_ST_BUSY)
  {
    if ((u16)(*(u16*)_TMN - start) >= max_frames)
      return 0;
  }

  // Phase 2: wait for it to finish (status becomes anything other than BUSY).
  while ((u16)(*(u16*)_TMN - start) < max_frames)
  {
    if (esp_rd_reg8(ESP_REG_STATUS) != ESP_ST_BUSY)
      return 1;
  }

  return 0;
}

int esp_create_obj(u32 size, u8 type)
{
  esp_wr_reg32(ESP_REG_DATA_SIZE, size);
  esp_wr_reg8(ESP_REG_OBJ_TYPE, type);
  esp_cmd(ESP_CMD_MAKE_OBJECT);
  esp_wait_busy(100);   // 2s - object allocation should be near-instant
  // +++ check error

  return esp_rd_reg8(ESP_REG_OBJ_HANDLE);
}
