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

// XMZ is inflated by the firmware directly into the incremental XM parser.
// Neither the packed file nor a complete unpacked XM object is retained.
bool load_xmz_stream()
{
  u32 left = filesize;
  u32 offset = 0;
  u16 logical, wire;
  u8 sectors;

  if (left <= 4)
  {
    last_esp_status = ESP_ERR_INV_SIZE;
    return false;
  }

  while (left)
  {
    logical = left >= FS_BUF_SIZE ? FS_BUF_SIZE :
              left >= 512 ? (u16)(left & ~511UL) : (u16)left;
    wire = (logical + 3) & ~3;
    sectors = (logical + 511) >> 9;
    wc_load512((u16)fs_buf, sectors);
    memset(fs_buf + logical, 0, wire - logical);

    esp_wr_reg32(ESP_REG_DATA_SIZE, wire);
    esp_wr_reg32(ESP_REG_DATA_OFFSET, offset ? 0 : filesize);
    esp_cmd(ESP_CMD_XMZ_STREAM_LOAD);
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
  return true;

fail:
  esp_cmd(ESP_CMD_BREAK);
  esp_wait_stream(ESP_ST_READY, 100);
  return false;
}

// S3M contains absolute paragraph offsets. The ESP parser returns the next
// requested byte offset. Keep the most recently read sectors cached; when a
// valid S3M layout points backwards, rewind WC's open-file stream and walk
// forward again to the requested sector.
bool load_s3m_stream()
{
  u32 disk_pos = 0, cache_base = 0;
  u16 cache_size = 0;
  u8 first = 1;

  if (!filesize)
  {
    last_esp_status = ESP_ERR_INV_SIZE;
    return false;
  }

  while (1)
  {
    u32 offset, end, sector_base;
    u16 wire, within;
    u8 sectors;

    esp_wr_reg32(ESP_REG_DATA_SIZE, 1024);
    esp_wr_reg32(ESP_REG_DATA_OFFSET, first ? filesize : 0);
    esp_cmd(ESP_CMD_S3M_STREAM_LOAD);
    first = 0;
    last_esp_status = esp_wait_stream(ESP_ST_DATA_M2S, 100);
    if (last_esp_status != ESP_ST_DATA_M2S) goto fail;
    offset = esp_rd_reg32(ESP_REG_DATA_OFFSET);
    wire = (u16)esp_rd_reg32(ESP_REG_DATA_SIZE);
    if (!wire || wire > 1024 || (wire & 3) || offset >= filesize) goto protocol_error;
    end = offset + wire;

    if (!(offset >= cache_base && end <= cache_base + cache_size))
    {
      sector_base = offset & ~511UL;
      if (sector_base < disk_pos)
      {
        wc_rewind_file();
        disk_pos = 0;
        cache_base = 0;
        cache_size = 0;
      }
      while (disk_pos < sector_base)
      {
        u32 gap = (sector_base - disk_pos) >> 9;
        u8 skip = gap > 8 ? 8 : (u8)gap;
        wc_load512((u16)fs_buf, skip);
        disk_pos += (u16)skip << 9;
      }
      within = (u16)(offset - sector_base);
      sectors = (within + wire + 511) >> 9;
      wc_load512((u16)fs_buf, sectors);
      cache_base = sector_base;
      cache_size = (u16)sectors << 9;
      disk_pos += cache_size;
    }
    within = (u16)(offset - cache_base);
    esp_send_dma_raw((u16)(fs_buf + within), *(u8*)_PAGE2, 4, wire >> 2);
    last_esp_status = esp_wait_stream(ESP_ST_READY, 500);
    if (last_esp_status != ESP_ST_READY) goto fail;
    if (esp_rd_reg32(ESP_REG_DATA_OFFSET) == 0xFFFFFFFFUL)
    {
      xm_handle = esp_rd_reg8(ESP_REG_OBJ_HANDLE);
      return true;
    }
  }

protocol_error:
  last_esp_status = ESP_ERR_INV_STATE;
fail:
  esp_cmd(ESP_CMD_BREAK);
  esp_wait_stream(ESP_ST_READY, 500);
  return false;
}
