/* layout_rx3.h -- single source of truth for the own full-GUI HW render (Cueline method).
 *
 * Canvas 1920x1200, rotated 90 to panel 1200x1920: panel x = CANVAS_H - y - h, panel y = x.
 * Every quad the own renderer draws goes through that mapping (the vertical-band bug).
 *
 * Known rects come from pi-controls.h (chrome, fb window, wave rects) and the dictated spec
 * (4deck/docs/10-GUI-SPEC.md). Firmware-INTERNAL element rects (deck info panels, hotcue rows,
 * beat-fx panel, browse rows, top/bottom tab labels) are TODO-MEASURE: they need full-res
 * firmware dumps per screen; nothing here guesses them. Until a screen is fully covered by our
 * own draw list, the firmware fb stays composed for that screen (explicit fallback, no partial
 * quads over firmware content).
 */
#ifndef LAYOUT_RX3_H
#define LAYOUT_RX3_H

#include "pi-controls.h"

/* canvas rects we already own */
#define LR_FB_WINDOW   FB_X, FB_Y, FB_W, FB_H          /* 160,100,1600,1000 */
#define LR_WAVE1       397, 181, 1123, 230
#define LR_WAVE2       397, 459, 1123, 230
#define LR_SIDE_L      0, 0, SIDE_W, CANVAS_H
#define LR_SIDE_R      (CANVAS_W-SIDE_W), 0, SIDE_W, CANVAS_H
#define LR_TOP         0, 0, CANVAS_W, TOP_H
#define LR_BOT         0, BOT_TOP, CANVAS_W, BOT_H

/* palette (spec): canvas bg, tiles, tabs, toggles, usb-stop, Cueline wave, playhead, grid */
#define LR_BG          0x00101820u
#define LR_TILE        0x001a222bu
#define LR_TAB_SRC     0x0008699cu
#define LR_TAB         0x001b4a5eu
#define LR_TOGGLE      0x0012623au
#define LR_USBSTOP     0x007a2f2fu
#define LR_WAVE_LOW    0x000057EAu
#define LR_WAVE_MID    0x00FE9B28u
#define LR_WAVE_HIGH   0x00F7EBD5u
#define LR_PLAYHEAD    0x00FF2828u
#define LR_GRID_BEAT   0x006E6E6Eu
#define LR_GRID_BAR    0x00B4B4B4u

/* MEASURED 2026-12-04 from full-res firmware dump scr_deck.png (canvas coords, +/-few px;
 * refine with dump-diff before the panel gate). Browse/info/utility still TODO. */
#define LR_REMAIN_BAR   176, 116, 784, 34
#define LR_SRCBOX1      176, 170, 214, 260     /* DECK1 + USB1 + key + bars */
#define LR_SRCBOX2      176, 450, 214, 250
#define LR_HOTCUE1_R1   176, 740, 764, 32      /* pads A-D deck1 */
#define LR_HOTCUE1_R2   176, 780, 764, 30      /* pads E-H deck1 */
#define LR_HOTCUE2_R1   980, 740, 770, 32
#define LR_HOTCUE2_R2   980, 780, 770, 30
#define LR_INFO1        176, 824, 764, 266     /* title/track/remain/tempo/bpm/quantize + mini wave */
#define LR_INFO2        980, 824, 770, 266
#define LR_BEATFX       1530, 170, 220, 390    /* type, ch select, time, bpm, beat, quantize */
#define LR_ZOOMGRID     1530, 590, 220, 30
#define LR_STATUSFX     1530, 640, 220, 60
/* MEASURED 2026-12-04 from scr_browse.png (numeric row/col edge scan): rows step ~62.4px. */
#define LR_BR_CATS      160, 160, 130, 820     /* ARTIST..REC, 9-10 rows ~91px */
#define LR_BR_HEADER    295, 163, 1463, 125    /* PREVIEW / TRACK column heads */
#define LR_BR_ROWS      295, 288, 1463, 687    /* 11 visible rows, h~62.4 */
#define LR_BR_PREVIEW   295, 288, 280, 62      /* per-row preview wave cell */
#define LR_BR_DECK1     170, 980, 770, 106     /* bottom deck strip in browse */
#define LR_BR_DECK2     970, 980, 780, 106
#define LR_TRACKMENU    1050, 100, 710, 580    /* popup: CANCEL/LOAD1/LOAD2/CUE-LOOP, items ~60px */
/* TODO-MEASURE: info/utility panels, pad page indicator, beat-loop pad row. */

#endif
