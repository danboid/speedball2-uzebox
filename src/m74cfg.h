/* Mode 748 configuration for Speedball 2 (included into every kernel and game source with -include).
** Addresses come from the generated gen/sb2_rom.h (tools/sb2_build.py). The kernel's sprite engine
** is off: KungFUze's blitter (src/kfb.s) draws the sprites, and src/main.c provides the RAM tile
** limits and the VRAM restore the engine would. */
#ifndef M74CFG_H
#define M74CFG_H
#include "sb2_rom.h"

#define M74_SPR_ENABLE     0      /* the kernel's sprite engine: not used (src/kfb.s draws the sprites) */
#define M74_MSK_ENABLE     0
/* (no recolour table: only the kernel's sprite engine needs one) */
#define M74_ROMMASK_OFF    0
/* RAM at the top: the 16-colour palette in the sound page's last 16 bytes (src/snd.s), the render
** stack at 0x1000-0x100F, the main stack 0x1010-0x10FF (240 bytes; the defaults leave 224, too few:
** the match's deepest calls with the video interrupt on top come within a few bytes of that) */
#define M74_PAL_OFF        0x0EF0
#define M74_VIDEO_STACK    0x1000
#ifndef KFB_SPI_PAD
#define KFB_SPI_PAD        1
#endif
#endif
