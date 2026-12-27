#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "esp_spi_defs.h"
typedef uint8_t u8;
typedef uintptr_t u16; // Allow host pointers for the Z80 DMA address argument.
typedef uint32_t u32;
#define FS_BUF_SIZE 2176
static u8 fs_buf[FS_BUF_SIZE], page, last_esp_status, xm_handle;
#define _PAGE2 (&page)
static u32 filesize, disk, sent, size_reg, offset_reg;
static int calls, breaks, failure, bad_offset, xmz_mode, rewinds;
static u8 handle_value;
static u8 byte_at(u32 p) { return (u8)(p * 37 + p / 251); }
static void wc_load512(u16 dest, u8 sectors)
{
  assert(dest == (uintptr_t)fs_buf);
  assert(sectors && sectors <= FS_BUF_SIZE / 512);
  for (u32 i=0; i<(u32)sectors*512; ++i) fs_buf[i]=byte_at(disk+i);
  disk += sectors*512;
}
static void wc_rewind_file(void) { disk=0; ++rewinds; }
static void esp_wr_reg32(u8 reg, u32 v)
{
  if(reg==ESP_REG_DATA_SIZE) size_reg=v;
  else { assert(reg==ESP_REG_DATA_OFFSET); offset_reg=v; }
}
static void esp_cmd(u8 cmd)
{
  if(cmd==ESP_CMD_BREAK) { ++breaks; return; }
  assert(cmd==(xmz_mode ? ESP_CMD_XMZ_STREAM_LOAD : ESP_CMD_XM_STREAM_LOAD));
  assert(offset_reg==(calls ? 0 : filesize));
  offset_reg=sent + (bad_offset ? 4 : 0);
  assert(size_reg && size_reg<=4096 && !(size_reg&3));
  ++calls;
}
static u8 esp_wait_stream(u8 wanted, u16 timeout)
{
  assert(timeout==100 || timeout==500);
  if(!breaks && calls==2 && failure==1 && wanted==ESP_ST_DATA_M2S) return ESP_ERR_OUT_OF_MEMORY;
  if(!breaks && calls==2 && failure==2 && wanted==ESP_ST_READY) return ESP_ERR_INV_XM;
  return wanted;
}
static u32 esp_rd_reg32(u8 reg) { return reg==ESP_REG_DATA_SIZE ? size_reg : offset_reg; }
static u8 esp_rd_reg8(u8 reg) { assert(reg==ESP_REG_OBJ_HANDLE); return handle_value; }
static void esp_send_dma_raw(u16 addr, u8 p, u16 len, u16 count)
{
  (void)p;
  assert(addr==(uintptr_t)fs_buf);
  assert(len && len<=512 && !(len&1) && count && count<=256);
  assert(len*count==size_reg);
  u32 logical=filesize-sent<size_reg ? filesize-sent : size_reg;
  for(u32 i=0;i<logical;++i) assert(fs_buf[i]==byte_at(sent+i));
  for(u32 i=logical;i<size_reg;++i) assert(fs_buf[i]==0);
  sent+=logical;
}
#include "../src/xm_stream.c"
static void reset(u32 size)
{
  filesize=size; disk=sent=size_reg=offset_reg=0;
  calls=breaks=failure=bad_offset=xmz_mode=rewinds=0; last_esp_status=0;
}
int main(void)
{
  const u32 sizes[]={1,3,4,511,512,513,4095,4096,4097,5452595};
  for(unsigned h=0;h<2;++h) for(unsigned i=0;i<sizeof(sizes)/sizeof(*sizes);++i)
  {
    reset(sizes[i]); handle_value=h ? 255 : 0;
    assert(load_xm_stream()); assert(sent==filesize && !breaks);
    assert(xm_handle==handle_value);
  }
  reset(0); assert(!load_xm_stream() && !calls && last_esp_status==ESP_ERR_INV_SIZE);
  reset(8192); failure=1; assert(!load_xm_stream() && breaks==1 && sent==(FS_BUF_SIZE/512)*512 && last_esp_status==ESP_ERR_OUT_OF_MEMORY);
  reset(8192); failure=2; assert(!load_xm_stream() && breaks==1 && last_esp_status==ESP_ERR_INV_XM);
  reset(8192); bad_offset=1; assert(!load_xm_stream() && breaks==1 && !sent);
  reset(513); xmz_mode=1; handle_value=255;
  assert(load_xmz_stream() && sent==filesize && xm_handle==255 && calls==2 && !breaks);
  reset(8192); xmz_mode=1; failure=1;
  assert(!load_xmz_stream() && sent==(FS_BUF_SIZE/512)*512 && breaks==1 && last_esp_status==ESP_ERR_OUT_OF_MEMORY);
  reset(4); xmz_mode=1;
  assert(!load_xmz_stream() && !calls && last_esp_status==ESP_ERR_INV_SIZE);
  puts("PASS: XM/XMZ stream chunks, padding, handles 0/255, errors and abort/reset");
}
