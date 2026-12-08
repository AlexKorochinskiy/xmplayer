// Included by main.c; kept separate for host protocol tests.
bool load_xm_stream()
{
  u32 left = filesize;
  u32 offset = 0;
  u16 logical, wire;
  u8 sectors;

  if (!left)
  {
    last_esp_status = ESP_ERR_INV_SIZE;
    return false;
  }
  while (left)
  {
    // Full 4K DMA batches, then whole sectors, then a 4-byte-aligned tail.
    // WC advances by sectors; only the final read may contain padding.
    logical = left >= FS_BUF_SIZE ? FS_BUF_SIZE :
              left >= 512 ? (u16)(left & ~511UL) : (u16)left;
    wire = (logical + 3) & ~3;
    sectors = (logical + 511) >> 9;
    wc_load512((u16)fs_buf, sectors);
    memset(fs_buf + logical, 0, wire - logical);
    esp_wr_reg32(ESP_REG_DATA_SIZE, wire);
    esp_wr_reg32(ESP_REG_DATA_OFFSET, offset ? 0 : filesize);
    esp_cmd(ESP_CMD_XM_STREAM_LOAD);
    last_esp_status = esp_wait_stream(ESP_ST_DATA_M2S, 100);
    if (last_esp_status != ESP_ST_DATA_M2S) goto fail;
    if (esp_rd_reg32(ESP_REG_DATA_OFFSET) != offset ||
        esp_rd_reg32(ESP_REG_DATA_SIZE) != wire)
    {
      last_esp_status = ESP_ERR_INV_STATE;
      goto fail;
    }
    esp_send_dma_raw((u16)fs_buf, *(u8*)_PAGE2,
                     wire >= 512 ? 512 : wire, wire >= 512 ? wire / 512 : 1);
    last_esp_status = esp_wait_stream(ESP_ST_READY, 500);
    if (last_esp_status != ESP_ST_READY) goto fail;
    left -= logical;
    offset += logical;
  }
  xm_handle = esp_rd_reg8(ESP_REG_OBJ_HANDLE);
  return true; // Already an XMC context: do NOT issue TRACK_INIT again.

fail:
  // Release a partially built context, preserving the original error code.
  esp_cmd(ESP_CMD_BREAK);
  esp_wait_stream(ESP_ST_READY, 500);
  return false;
}
