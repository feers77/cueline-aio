#ifndef PI_CONTROLS_H
#define PI_CONTROLS_H
/* Override at build time: gcc -DRX3_ROOT_PATH='"/home/you/rx3-rootfs"' ... (install.sh does this). */
#ifndef RX3_ROOT_PATH
#define RX3_ROOT_PATH "/home/rx3/rx3-rootfs"
#endif
#define UI_STATE RX3_ROOT_PATH "/dev/rx3-ui-state"
#define UI_CONTROL RX3_ROOT_PATH "/dev/rx3-control"
/* ---- Canvas layout ----------------------------------------------------------------------------
 * We composite into a 1920x1200 landscape canvas and the G2D rotates it 90 degrees onto the
 * 1200x1920 portrait panel, so canvas x/y are exactly what the user sees: x left-to-right,
 * y top-to-bottom. The firmware's own fb0 (1280x800) is scale-copied into the FB_* rect at 5/4,
 * and EVERYTHING OUTSIDE that rect is our chrome: a top strip, two side strips and a bottom strip.
 * These are the single source of truth -- the presenter's copy/blit rects, the touch bridge's hit
 * test and the waveform overlay's canvas->fb mapping are all derived from them, so the drawn
 * layout and the touched layout cannot drift apart. */
#define CANVAS_W 1920
#define CANVAS_H 1200
#define FB_X     160
#define FB_Y     100
#define FB_W     1600
#define FB_H     1000
#define TOP_H    FB_Y                    /* top strip  y[0..100)      : the RX3's on-screen button row */
#define SIDE_W   FB_X                    /* side strips x[0..160) and x[1760..1920): per-deck controls */
#define BOT_TOP  (FB_Y+FB_H)             /* bottom strip y[1100..1200): global controls */
#define BOT_H    (CANVAS_H-BOT_TOP)
struct command {int key,operation,channel,value;float analog;int extra;};
struct ui_state {unsigned magic;float level[6];unsigned pressed;unsigned headphone_cue;int cursor_x,cursor_y,cursor_visible;unsigned xfader_on;unsigned vinyl_on;};
/* Each button carries its own canvas rect. The old version derived rects from a grid, which only
 * worked while every button was the same size and in one bar; the three strips have different
 * geometry, so the rect is explicit and both the drawing and the hit test read it. */
/* A button that toggles something must LOOK different when that thing is on, otherwise the only
 * feedback is on the firmware's own screen -- and for MASTER TEMPO there is none there at all.
 * `st` says where the on/off state comes from; an ST_NONE button is never dimmed. */
#define ST_NONE   0
#define ST_XFADER 1   /* our own crossfader-forwarding toggle, from ui_state */
#define ST_USB    2   /* lit while a stick is mounted in this button's slot (channel) */
#define ST_LED    3
#define ST_WIFI   5   /* lit while Linux is connected to a Wi-Fi network (wifi-helper) */
#define ST_VINYL  4   /* our vinyl-mode toggle per deck, from ui_state.vinyl_on (shim owns it)   /* lit from the firmware's OWN led table (id in `led`, deck = channel), so
                       * the button can never disagree with the machine about what is on */
struct button {const char *label;int key,channel,scroll;unsigned color;short x,y,w,h;unsigned char st,led;};
#define UI_LEDS RX3_ROOT_PATH "/tmp/rx3-leds"
/* Keys at or above this are OURS, handled inside the touch bridge and never written to the
 * firmware's control FIFO. */
#define KEY_LOCAL_BASE   0x10000
#define KEY_LOCAL_XFADER 0x10001
#define KEY_LOCAL_TUTORIAL 0x10004 /* opens the TUTORIAL CUELINE panel (tutorial_panel.h) */
#define KEY_LOCAL_WIFI   0x10003   /* opens the WI-FI panel (wifi_panel.h): Linux, not the firmware */
/* (0x10002 was 4 BEAT LOOP, on the touch strip and on the FLX6's DECK 3/4 buttons; removed
 * 2026-12-05 at the operator's request. If it ever returns: the RX3 has no 4-beat-loop key; pad 5
 * (0x411b) is 4 beats only on BEAT LOOP page 1 (pads orange ff8c00, mode key 0x4114), and holding
 * LOOP IN (0x410c) for 0.72 s sets one from any pad mode. See git history before tag v1-gpu-stable.) */
/* SHORTCUT: key 0x210 in the firmware's own key table (keycodes.txt: "0210 Shortcut"). It was
 * left unbound for a long time because 0x207 and 0x208 were probed instead -- those are Media PC
 * and Media RB. The SHORTCUT screen is where WAVEFORM COLOR (BLUE / RGB / 3BAND) is chosen. */
#define KEY_SHORTCUT 0x210
#define TOPCELL  (CANVAS_W/8)            /* 8 cells across the top and bottom strips */
#define SIDEBTN_H 110                    /* per-deck side buttons */
#define SIDEBTN_Y 160
#define USBSTOP_Y 950                    /* far down the strip, away from the controls above it:
                                          * unmounting the stick mid-set is the one touch on this
                                          * screen you cannot take back, so it does not sit next
                                          * to buttons reached for while playing. */
#define WIFIBTN_Y 960
#define NBUTTONS 23
/* Phase meter (4 beats per deck, CDJ-3000 style): top strip, cells 2-4, between BROWSE and SEARCH
 * -- where the eye already is while mixing. TAG LIST, PLAYLIST, SEARCH and SHORTCUT, which are reached for
 * between tracks rather than during them, moved to the bottom strip to make the room.
 * PHASE_X is where the blocks start; the "PHASE" caption sits in the 110 px to its left. */
#define PHASE_X   663                     /* caption (106) + blocks (700) centred on the canvas */
#define PHASE_Y   10
#define PHASE_W   700
#define PHASE_H   (TOP_H-20)
/* Top strip: the eight buttons that sit around the screen on a real XDJ-RX3, in the same order,
 *   here as touch. Sides: per-deck controls -- LEFT strip is deck 1, RIGHT strip is deck 2, the
 *   usual DJ convention (the two decks are stacked vertically on the firmware's screen, so the
 *   strip position, not its height, is what names the deck). Bottom: global controls.
 * PLAY, LOAD, BACK, UP/DOWN and ENTER are deliberately absent -- they are all on the FLX6 (the
 *   browse rotary turns, pushes to enter, and has its own BACK), and duplicating them on the touch
 *   strip spent slots on the things the controller always has under the hand. */
static const struct button buttons[NBUTTONS]={
 /* --- top strip: the RX3's screen keys used while playing; cells 2-4 are the phase meter --- */
 {"SOURCE",        0x201,0,0,0x08699c, 0*TOPCELL,0,TOPCELL,TOP_H},
 {"BROWSE",        0x202,0,0,0x08699c, 1*TOPCELL,0,TOPCELL,TOP_H},
 {"INFO",          0x20b,0,0,0x1b4a5e, 6*TOPCELL,0,TOPCELL,TOP_H},
 {"MENU / UTILITY",0x206,0,0,0x1b4a5e, 7*TOPCELL,0,TOPCELL,TOP_H},
 /* --- left strip: deck 1 --- */
 {"M.TEMPO",0x4108,1,0,0x08699c, 0,SIDEBTN_Y+0*130,SIDE_W,SIDEBTN_H,ST_LED,6},
 {"TEMPO RANGE",0x4107,1,0,0x1b4a5e, 0,SIDEBTN_Y+1*130,SIDE_W,SIDEBTN_H},
 {"VINYL",0x4104,1,0,0x12623a, 0,SIDEBTN_Y+2*130,SIDE_W,SIDEBTN_H,ST_VINYL,0},
 /* SEARCH, CDJ style: held = scan through the track; turning the jog while held scans faster
  *  (the firmware does that itself, as on the RX3's own SEARCH buttons). */
 {"<< SEARCH",0x4120,1,0,0x1b4a5e, 0,SIDEBTN_Y+3*130,SIDE_W,SIDEBTN_H},
 {"SEARCH >>",0x411f,1,0,0x1b4a5e, 0,SIDEBTN_Y+4*130,SIDE_W,SIDEBTN_H},
 /* --- right strip: deck 2 --- */
 {"M.TEMPO",0x4108,2,0,0x08699c, CANVAS_W-SIDE_W,SIDEBTN_Y+0*130,SIDE_W,SIDEBTN_H,ST_LED,6},
 {"TEMPO RANGE",0x4107,2,0,0x1b4a5e, CANVAS_W-SIDE_W,SIDEBTN_Y+1*130,SIDE_W,SIDEBTN_H},
 {"VINYL",0x4104,2,0,0x12623a, CANVAS_W-SIDE_W,SIDEBTN_Y+2*130,SIDE_W,SIDEBTN_H,ST_VINYL,0},
 {"<< SEARCH",0x4120,2,0,0x1b4a5e, CANVAS_W-SIDE_W,SIDEBTN_Y+3*130,SIDE_W,SIDEBTN_H},
 {"SEARCH >>",0x411f,2,0,0x1b4a5e, CANVAS_W-SIDE_W,SIDEBTN_Y+4*130,SIDE_W,SIDEBTN_H},
 /* --- bottom strip. USB STOP in the two corners, one per slot and as far from the playing hand
  *     as the screen allows (unmounting a stick mid-set is the one touch here that cannot be
  *     taken back); CROSSFADER in the centre, under the mixer it belongs to; the library keys in
  *     between. --- */
 {"USB STOP 1",0x8002,1,0,0x7a2f2f, 0*TOPCELL,BOT_TOP,TOPCELL,BOT_H,ST_USB,0},
 {"TAG LIST",      0x203,0,0,0x1b4a5e, 1*TOPCELL,BOT_TOP,TOPCELL,BOT_H},
 {"PLAYLIST",      0x204,0,0,0x1b4a5e, 2*TOPCELL,BOT_TOP,TOPCELL,BOT_H},
 {"CROSSFADER ON/OFF",KEY_LOCAL_XFADER,0,0,0x12623a, 3*TOPCELL,BOT_TOP,2*TOPCELL,BOT_H,ST_XFADER,0},
 {"SEARCH",        0x205,0,0,0x1b4a5e, 5*TOPCELL,BOT_TOP,TOPCELL,BOT_H},
 {"SHORTCUT",KEY_SHORTCUT,0,0,0x1b4a5e,6*TOPCELL,BOT_TOP,TOPCELL,BOT_H},
 {"USB STOP 2",0x8002,2,0,0x7a2f2f, 7*TOPCELL,BOT_TOP,TOPCELL,BOT_H,ST_USB,0},
 /* --- WI-FI: bottom of the right strip, well below the deck controls -- it is a system setting,
  *     not something reached for while playing. --- */
 {"WI-FI",KEY_LOCAL_WIFI,0,0,0x1b4a5e, CANVAS_W-SIDE_W,WIFIBTN_Y,SIDE_W,SIDEBTN_H+20,ST_WIFI,0},
 /* --- TUTORIAL CUELINE: the on-screen guide, opposite WI-FI. --- */
 {"TUTORIAL",KEY_LOCAL_TUTORIAL,0,0,0x8a4a12, 0,WIFIBTN_Y,SIDE_W,SIDEBTN_H+20}
};
/* Canvas point -> button index, or -1. Linear over 22 rects: a few hundred ns on a touch begin,
 * which happens at human speed, so there is nothing to optimise here. */
static int button_at(int x,int y){
 for(int i=0;i<NBUTTONS;i++){const struct button*b=&buttons[i];
  if(x>=b->x&&x<b->x+b->w&&y>=b->y&&y<b->y+b->h)return i;}
 return -1;}
/* Where the 1920x1200 canvas lands on a panel of W x H pixels when drawn rotated `rot` degrees clockwise:
   the letterboxed footprint is lw x lh canvas units scaled by sc, placed at (ox,oy). The presenter and the
   touch bridge both use this, so what is drawn and what is touched always agree. */
struct layout {int W,H,rot,lw,lh,dw,dh,ox,oy;double sc;};
static struct layout make_layout(int W,int H,int rot){
 struct layout L={W,H,rot};int side=rot==90||rot==270;L.lw=side?1200:1920;L.lh=side?1920:1200;
 double sx=W*1.0/L.lw,sy=H*1.0/L.lh;L.sc=sx<sy?sx:sy;L.dw=(int)(L.lw*L.sc);L.dh=(int)(L.lh*L.sc);L.ox=(W-L.dw)/2;L.oy=(H-L.dh)/2;return L;}
/* Panel pixel -> canvas pixel. Outside the footprint: returns 0 when clamp is 0, else clamps to the nearest edge. */
static int panel_to_canvas(const struct layout*L,int px,int py,int clamp,int*cx,int*cy){
 int inside=px>=L->ox&&px<L->ox+L->dw&&py>=L->oy&&py<L->oy+L->dh;if(!inside&&!clamp)return 0;
 int u=(int)((px-L->ox)/L->sc),v=(int)((py-L->oy)/L->sc);
 if(u<0)u=0;if(u>=L->lw)u=L->lw-1;if(v<0)v=0;if(v>=L->lh)v=L->lh-1;
 switch(L->rot){case 90:*cx=v;*cy=1199-u;break;case 180:*cx=1919-u;*cy=1199-v;break;case 270:*cx=1919-v;*cy=u;break;default:*cx=u;*cy=v;}
 return 1;}
/* RX3_ROTATE picks the rotation (0/90/180/270, clockwise); otherwise portrait panels get 90, landscape 0. */
static int rotation_for(int W,int H){const char*e=getenv("RX3_ROTATE");
 if(e&&*e){int r=atoi(e);if(r==0||r==90||r==180||r==270)return r;fprintf(stderr,"RX3_ROTATE=%s ignored: use 0, 90, 180 or 270\n",e);}
 return H>W?90:0;}
/* RX3_FB names the framebuffer to draw on (rx3-env.sh picks the DSI panel when one exists). */
static const char *fb_device(void){const char*e=getenv("RX3_FB");return e&&*e?e:"/dev/fb0";}
/* The side touch faders are gone: the FLX6 has real ones under the hand. The strips they occupied
 * now carry the per-deck controls above. The chrome is still fully static, which is what lets the
 * presenter rotate only the centre of the canvas on almost every frame. */
#define KEY_CROSSFADER 0x6017
#endif
