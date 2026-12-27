// This project now builds under SDCC 4.6.0 + `--sdcccall 1` (SDCC's
// register calling convention) - see build.bat for why this is pinned
// PER-PROJECT, independent of the rest of ft812sdk (which stays on 4.0.0).
// This lets us link directly against demyanenko-d/VGMPLAY.WMF's real,
// hardware-tested wc_api library (wc_api.lib, assembled verbatim from
// their src_sdcc/lib/wc_api/*.s with the SAME SDCC 4.6.0's sdasz80) instead
// of our own hand-rolled __naked wrappers - our attempts at PRSRW+PRIAT (in
// three different shapes: globals-based single function, two separate
// naked functions, and a stack-based hand-port of their EXX logic) all
// corrupted esp32 file loading in ways never fully root-caused.
//
// Keyboard handling went through a raw-PS/2-FIFO rewrite (keys.c, since
// reverted) attempting to match how VGMPLAY.WMF's own player reads keys.
// That approach caused two confirmed hardware regressions - esp32 file
// transfers failing (ESP_ERR_INV_XM, 0x90, right after upload) and, once
// wc_int_pl() was worked around, the keyboard not responding at all (WC's
// own interrupt-driven PS/2 scan competes with raw FIFO reads for the same
// hardware) - so it's back to these simple WC-#6006-API wrappers
// (wc_key_esc/pgup/pgdn/space, plus wc_key_enter for PgDn's alternate).
// Their key-check constants (wc_key_esc=0x17, wc_key_pgup=0x19,
// wc_key_pgdn=0x1A, wc_key_enter=0x16) were confirmed to exactly match our
// own _ESC/_PGU/_PGD/_ENKE constants in wc_api.h - same underlying WC
// #6006 API, just a different project's wrapper names.
//
// Everything below is just extern declarations for symbols the linker
// pulls out of wc_api.lib (added to build.bat) - no bodies here.
void wc_prwow(void *win);
void wc_rresb(void *win);
u8   wc_load512(u16 dest, u8 blocks);

// Reposition the currently open file to its beginning. S3M uses absolute
// paragraph pointers which are not required to be monotonic.
void wc_rewind_file(void) __naked
{
  __asm
    ld a, #_GIPAGPL
    jp _WCAPI
  __endasm;
}
u8   wc_key_esc(void);
u8   wc_key_pgup(void);
u8   wc_key_pgdn(void);
u8   wc_key_space(void);
u8   wc_key_enter(void);
u8   wc_key_tab(void);
u8   wc_key_up(void);
u8   wc_key_down(void);
u8   wc_kbscn(u8 mode);
u8 wc_fentry(u16 name);
void wc_gdir(void);
void wc_gfile(void);
void wc_tentry(u16 dest);
u8 wc_stream_bc(u8 mode, u16 device) __naked
{
  mode; device;
  __asm
    push ix
    ld b,d
    ld c,e
    ld d,a
    ld a,#_STREAM
    call _WCAPI
    pop ix
    ret
  __endasm;
}

// Waits for all keys to be reported released from WC's own point of view -
// called once at the top of main_start(), after wc_gedpl(). Needed because
// the plugin is launched BY an Enter keypress (or F3): without this, the
// very first wc_key_enter() check in the main loop can still see that same
// launch keypress as "down" and immediately treat it as a fresh Enter,
// jumping to the next file right after loading with no real keypress -
// confirmed on hardware, reproduces the same way whether Enter is read via
// this library's wc_key_enter() or via the raw-PS/2 rewrite that preceded
// it (see the file header comment) - a real human-timing race (the user
// hasn't necessarily released Enter yet by the time the file's done
// loading), not a bug tied to either keyboard-reading mechanism
// specifically.
void wc_key_wait_release(void);

void wc_gedpl(void);
void wc_prsrw(void *win, const u8 *text, u8 y, u8 x, u16 len);
void wc_prsrw_attr(void *win, const u8 *text, u8 y, u8 x, u16 len, u8 attr);

// y/x are 1-based; returns the character cell's address (relative to the
// #C000 window GADRW/PRWOW/PRSRW etc. all leave mapped in on exit) - see
// main.c's bar_attr_ofs for how the attribute-plane byte is derived from it.
u16 wc_gadrw(void *win, u8 y, u8 x);

// param_num is 1-based (matching WC's own PRM_PL doc, "i:A' - номер
// параметра (от 1 до 8)" - NOT 0-based as a third-party reference wrongly
// suggested, see main.c's stop_on_error()); returns the 1-based selected
// option index ("от 1 до 10"), or 0xFF if the plugin header doesn't declare
// that parameter at all.
u8 wc_prm_pl(u8 param_num);

// wc_exit is ours, not theirs - it unwinds our own crt0.s's saved SP
// (_ret_sp) to return control to WC, so there's no equivalent in their
// library to borrow. Adjusted for sdcccall(1): a single u8 argument now
// arrives directly in A (per their types.h's documented convention),
// not on the stack.
void spectrum_restore(void);
void wc_exit(u8 rc) __naked
{
  rc;  // to avoid SDCC warning
  __asm
    push af
    call _spectrum_restore
    pop af
    ld sp, (_ret_sp)
    ret
  __endasm;
}
