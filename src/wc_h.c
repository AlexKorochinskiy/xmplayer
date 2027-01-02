
#include <defs.h>
#include <wc_h.h>

// STOPONERROR_PARAM: index passed to wc_prm_pl() to read this back (0-based,
// so this is the 1st and only declared parameter). Its declared options are
// "0" (default, at 1-based option index 1 - keep the old auto-advance
// behavior) and "1" (option index 2 - stop instead of moving to the next
// file after an error). See main.c's error_oom()/error_playback().
#define STOPONERROR_PARAM 0

static const WC_HDR hdr =
{
  /* +00 -reserved-          */   "",
  /* +16 Magic string        */   {'W', 'i', 'l', 'd', 'C', 'o', 'm', 'm', 'a', 'n', 'd', 'e', 'r', 'M', 'D', 'L'},
  /* +32 Format version      */   10,   // WC_PLUGIN_VERSION - v1.09+ needed for the INI param list below (PRM_PL)
  /* +33 -reserved-          */   "",
  /* +34 Number of pages     */   2,
  /* +35 Page at 0x8000      */   0,
  /* +36 Page definitions    */   {
  /*  +0 Page, +1 NBlocks    */     {0, N_BLK0}, {1, 3}
  /*                         */   },
  /* +48 -reserved-          */   "",
  /* +64 Extensions          */   {
  /*                         */     {'X', 'M', ' '},
  /*                         */     {'X', 'M', 'Z'},
  /*                         */     {'S', '3', 'M'},
  /*                         */     {'M', '3', 'U'},
  /*                         */     {'P', 'L', 'S'}
  /*                         */   },
  /* +160 0x00               */   "",
  /* +161 Max file size      */   0xFFFFFFFF,
  /* +165 Plugin name        */   "XM Player + Radio v0.2",
  /* +197 Starting condition */   SC_MENU,   // also run by extension
  /* +198 reserved; volume record at +228, four levels + complements */
                                {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                                 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                                 'X','M','V','O','L','0','0','1',
                                 8,8,8,8,247,247,247,247},
  /* +260 INI parameters     */   {
  /* record length (incl. this byte): 1+1+11+1+4 = 18 */   18,
  /* default option (1-based)                        */   1,
  /* parameter name, no terminator, no CAPS           */   's','t','o','p','o','n','e','r','r','o','r',
  /* option count                                     */   2,
  /* "0",0, "1",0                                     */   '0', 0, '1', 0,
  /* end of parameter list                            */   0
  /*                                                   */   }
};
