// Standalone overlay, linked into the idle fs_buf. No static writable data:
// crt0 does not initialize it, and the whole overlay is reloaded each call.
#include "volume_links.h"
#include <string.h>

typedef unsigned char u8;
typedef unsigned int u16;

#define stream ((u8 (*)(u8,u16))LINK_wc_stream_bc)
#define entry ((u8 (*)(u16))LINK_wc_fentry)
#define gfile ((void (*)(void))LINK_wc_gfile)
#define load ((u8 (*)(u16,u8))LINK_wc_load512)
#define tentry ((void (*)(u16))LINK_wc_tentry)
#define atten (*(u8*)LINK_volume_atten)
#define ext (*(u8*)LINK_file_ext)
#define dirty (*(u8*)LINK_volume_dirty)
#define set_status ((void (*)(const char*))LINK_xm_set_status)
#define wait_esc ((void (*)(void))LINK_wait_esc_key)
#define sector ((u8*)(LINK_fs_buf+1152))
#define verify ((u8*)(LINK_fs_buf+1664))

u8 save_sector(u16 address) __naked
{
  address;
  __asm
    push ix
    ld b,#1
    ld a,#0x31
    call #0x6006
    pop ix
    ret
  __endasm;
}

u8 settings_io(u8 save)
{
  u8 ok = 0, status, slot = ext < 3 ? ext : 3;
  if (!save) atten = 8;
  stream(0xfe, 0xffff); // preserve current media stream in 0
  if (stream(0xfd, 0xffff)) goto done; // WC directory on its own device
  sector[0] = 0;
  strcpy((char*)sector+1, "XMPLAY.WMF");
  if (!entry((u16)sector)) goto done;
  if (save)
  {
    tentry((u16)verify);
    if (verify[11] & 1) goto done; // respect FAT read-only attribute
  }
  gfile();
  status = load((u16)sector, 1);
  if (status || memcmp(sector+16, "WildCommanderMDL", 16) ||
      memcmp(sector+228, "XMVOL001", 8) ||
      memcmp(sector+165, "XM Player + Radio v0.2", 22) ||
      sector[34] != 2 || sector[35] || sector[36] || sector[37] != 32 ||
      sector[38] != 1 || sector[39] != 3) goto done;
  if (!save)
  {
    if (sector[236+slot] != 255 &&
        (u8)(sector[236+slot] ^ sector[240+slot]) == 255)
      atten = sector[236+slot];
    ok = 1;
    goto done;
  }
  if (sector[236+slot] == atten && sector[240+slot] == (u8)(atten ^ 255))
  { ok = 1; goto done; } // no unnecessary SD writes
  sector[236+slot] = atten;
  sector[240+slot] = atten ^ 255;
  gfile(); // rewind the selected WMF, NOT the media file passed to the plugin
  if (save_sector((u16)sector)) goto done;
  gfile();
  if (load((u16)verify, 1)) goto done;
  ok = !memcmp(sector, verify, 512);
done:
  stream(0, 0xffff);
  dirty = 0;
  if (save && !ok)
  {
    set_status("Volume save error: Esc");
    wait_esc();
  }
  return ok;
}
