
// This project now builds under SDCC 4.6.0 + `--sdcccall 1` (SDCC's
// register calling convention) - see build.bat for why this is pinned
// PER-PROJECT, independent of the rest of ft812sdk (which stays on 4.0.0).
// This lets us link directly against demyanenko-d/VGMPLAY.WMF's real,
// hardware-tested wc_api library (vgm_wc_api.lib, assembled verbatim from
// their src_sdcc/lib/wc_api/*.s with the SAME SDCC 4.6.0's sdasz80) instead
// of our own hand-rolled __naked wrappers - our attempts at PRSRW+PRIAT (in
// three different shapes: globals-based single function, two separate
// naked functions, and a stack-based hand-port of their EXX logic) all
// corrupted esp32 file loading in ways never fully root-caused.
//
// Their key-check constants (wc_key_esc=0x17, wc_key_pgup=0x19,
// wc_key_pgdn=0x1A) were confirmed to exactly match our own _ESC/_PGU/_PGD
// constants in wc_api.h before relying on them - same underlying WC #6006
// API, just a different project's wrapper names.
//
// Everything below is just extern declarations for symbols the linker
// pulls out of vgm_wc_api.lib (added to build.bat) - no bodies here.
void wc_prwow(void *win);
void wc_rresb(void *win);
u8   wc_load512(u16 dest, u8 blocks);
u8   wc_key_esc(void);
u8   wc_key_pgup(void);
u8   wc_key_pgdn(void);
void wc_prsrw(void *win, const u8 *text, u8 y, u8 x, u16 len);
void wc_prsrw_attr(void *win, const u8 *text, u8 y, u8 x, u16 len, u8 attr);

// wc_exit is ours, not theirs - it unwinds our own crt0.s's saved SP
// (_ret_sp) to return control to WC, so there's no equivalent in their
// library to borrow. Adjusted for sdcccall(1): a single u8 argument now
// arrives directly in A (per their types.h's documented convention),
// not on the stack.
void wc_exit(u8 rc) __naked
{
  rc;  // to avoid SDCC warning
  __asm
    ld sp, (_ret_sp)
    ret
  __endasm;
}

// _TURBOPL (0x0E) is also ours - not wrapped by vgm_wc_api.lib. Our
// esp_wait_busy()/esp_wr_end()/etc. timeouts are plain iteration counters,
// not real-time based, so they implicitly assume a specific Z80 clock; if WC
// was left in turbo mode before the plugin started, the same iteration
// budget covers less real time and could cut SPI exchanges with the esp32
// short. Pinning a known frequency for the whole plugin lifetime removes
// that as a variable - set once at startup, left as-is on exit (per user
// request, not restored to whatever WC had before). No parameters (avoids
// depending on exactly how two u8 args would be register-assigned under
// --sdcccall 1 - not worth the risk for a fixed value), and IX isn't
// preserved since _WCAPI clobbering it is already tolerated by every other
// call in this file.
void wc_set_freq_14mhz() __naked
{
  __asm
    ld b, #0x00      ; type: Z80 frequency
    ld c, #0x02      ; %10 = 14 MHz
    ld a, #_TURBOPL
    jp _WCAPI
  __endasm;
}
