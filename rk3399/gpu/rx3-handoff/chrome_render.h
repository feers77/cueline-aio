#ifndef CHROME_RENDER_H
#define CHROME_RENDER_H
#include <dirent.h>
#include "wifi_panel.h"
/* chrome_render.h -- the 1920x1200 CPU canvas and everything drawn onto it by us rather than by
 * the player: the button row, the side strips, their text, and the on/off state they show.
 *
 * Extracted from fb-present-atomic-wave.c so the GPU compositor can draw the identical chrome.
 * It is shared rather than copied on purpose: two copies of the button table's rendering would
 * drift, and a button that lies about what is switched on is worse than no button.
 *
 * Include AFTER pi-controls.h (buttons[], NBUTTONS, ST_*, UI_LEDS, RX3_ROOT_PATH, struct ui_state)
 * and after the freetype headers. The caller owns `face` initialisation and points `frame` at the
 * canvas it wants drawn into.
 */

static uint32_t canvas_cpu[1920*1200],chrome[1920*1200];static uint32_t *frame=canvas_cpu;
static volatile sig_atomic_t g_dump=0;  /* SIGUSR1 -> dump the scanout buffer (what the panel shows) to a file */
static void ondump(int s){(void)s;g_dump=1;}
#define CANVAS_BYTES (1920u*1200u*4u)
static FT_Face face;
static FT_Face face_reg;        /* optional regular weight for body text: ask glyph_get for size|0x1000 */
static void box(int x,int y,int w,int h,uint32_t c){for(int yy=y;yy<y+h;yy++)for(int xx=x;xx<x+w;xx++)if(xx>=0&&xx<1920&&yy>=0&&yy<1200)frame[yy*1920+xx]=c;}
/* Glyph cache. label() used to call FT_Set_Pixel_Sizes + FT_Load_Char(FT_LOAD_RENDER) for every
 * character of every label on every frame -- and twice over, once to measure the string width and
 * again to draw it. That is ~60 glyph rasterisations per frame for the six VU meters alone, and
 * profiling (RX3_PROF=1) put the widgets at 3.3ms of a 9.6ms render: the largest single slice,
 * more than the waveform itself. The glyphs are a tiny fixed set, so rasterise each (size,char)
 * once and keep the bitmap. */
typedef struct { int size, ch, w, h, left, top, adv; unsigned char *bm; } glyph_t;
static glyph_t gcache[2048];   /* 256 until the WI-FI keyboard added a hundred characters in three sizes */
 static int gcount=0;
static glyph_t* glyph_get(int size,int ch){
 for(int i=0;i<gcount;i++) if(gcache[i].size==size && gcache[i].ch==ch) return &gcache[i];
 if(gcount>=(int)(sizeof gcache/sizeof gcache[0])) return 0;
 FT_Face fc=((size&0x1000)&&face_reg)?face_reg:face;
 FT_Set_Pixel_Sizes(fc,0,size&0xfff);
 if(FT_Load_Char(fc,ch,FT_LOAD_RENDER)) return 0;
 FT_GlyphSlot g=fc->glyph;
 glyph_t*e=&gcache[gcount];
 e->size=size; e->ch=ch; e->w=(int)g->bitmap.width; e->h=(int)g->bitmap.rows;
 e->left=g->bitmap_left; e->top=g->bitmap_top; e->adv=(int)(g->advance.x>>6); e->bm=0;
 if(e->w>0 && e->h>0){
  e->bm=malloc((size_t)e->w*e->h);
  if(!e->bm) return 0;
  for(int y=0;y<e->h;y++)
   memcpy(e->bm+(size_t)y*e->w, g->bitmap.buffer+(size_t)y*g->bitmap.pitch, (size_t)e->w);
 }
 gcount++;
 return e;
}
static void label(int cx,int cy,const char *s,int size,uint32_t c){
 int w=0;for(const char*p=s;*p;p++){glyph_t*g=glyph_get(size,(unsigned char)*p); if(g) w+=g->adv;}
 int x=cx-w/2;
 for(const char*p=s;*p;p++){glyph_t*g=glyph_get(size,(unsigned char)*p); if(!g) continue;
 for(int y=0;y<g->h;y++)for(int i=0;i<g->w;i++){
 int px=x+g->left+i,py=cy+size/3-g->top+y;unsigned a=g->bm[(size_t)y*g->w+i];
 if(px<0||px>=1920||py<0||py>=1200||!a)continue;uint32_t old=frame[py*1920+px],v=0;
 for(int k=0;k<3;k++){unsigned shift=k*8;v|=((((c>>shift)&255)*a+((old>>shift)&255)*(255-a))/255)<<shift;}frame[py*1920+px]=v;
 }x+=g->adv;}
}
/* ---- button on/off state -------------------------------------------------------------------
 * A button that toggles something has to LOOK different when that thing is on; otherwise the only
 * feedback is on the firmware's own screen, and for MASTER TEMPO there is none there at all.
 * Where the firmware publishes a light for the control we read ITS table, so the button cannot
 * disagree with the machine about what is on. Refreshed a few times a second rather than every
 * frame: it feeds the chrome hash, and the chrome is only redrawn when that hash changes. */
static unsigned btnstate=0;                  /* bit i = button i is ON (or is not a toggle) */
static unsigned char ledbuf[16+64*16];
static int ledok=0;
static long long state_us=0;
/* Is a stick REALLY in this slot right now? The old test was "does <mount>/PIONEER stat", which
 * stays true after the stick is pulled: the mount is still there, and the kernel answers stat()
 * for a cached directory entry of a device that no longer exists. So the USB STOP button stayed
 * lit with nothing plugged in. The truth is in two places and both must agree: the slot's
 * directory is a mount point (/proc/self/mounts), and the block device it was mounted from still
 * exists (its /dev node disappears the moment the stick leaves the bus). */
static int usb_present(int slot){
 char want[256]; int wl=snprintf(want,sizeof want,RX3_ROOT_PATH "/media/usb%d/",slot);
 FILE *f=fopen("/proc/self/mounts","r"); if(!f) return 0;
 char line[1024],dev[256],mp[512]; int found=0;
 while(fgets(line,sizeof line,f)){
  if(sscanf(line,"%255s %511s",dev,mp)!=2) continue;
  if(strncmp(mp,want,(size_t)wl)) continue;
  if(!strncmp(dev,"/dev/",5)){ if(!access(dev,F_OK)) found=1; }
  else found=1;                      /* an overlay or bind: no device node to check */
 }
 fclose(f);
 return found;
}
static int led_lit(int id,int deck){
 if(!ledok) return 0;
 size_t o=16+((size_t)id*2+(deck?deck-1:0))*8;
 if(o+8>sizeof ledbuf) return 0;
 const unsigned char*e=ledbuf+o;
 if(!e[0]||e[2]) return 0;        /* absent, or the firmware is holding it off */
 return e[1]==1||e[1]==2||e[1]==3;
}
/* Is a DJ controller on the bus? (AlphaTheta/Pioneer DJ vendor id 2b73: FLX6, FLX4, DDJ-400.)
 * Read from /sys, never lsusb: lsusb can hang on a descriptor read. The deck cannot play without
 * one -- it is the control surface AND the sound card AND the clock -- so its absence is shown on
 * screen (draw_controller_notice) instead of leaving a deck that looks alive and does nothing. */
static int ctl_present=1;
static int controller_on_bus(void){
 DIR *d=opendir("/sys/bus/usb/devices"); if(!d) return 1;      /* cannot tell: do not cry wolf */
 struct dirent *e; int found=0;
 while(!found&&(e=readdir(d))){
  if(e->d_name[0]=='.') continue;
  char p[300],v[8]={0}; snprintf(p,sizeof p,"/sys/bus/usb/devices/%s/idVendor",e->d_name);
  int f=open(p,O_RDONLY); if(f<0) continue;
  if(read(f,v,4)==4&&!memcmp(v,"2b73",4)) found=1;
  close(f);
 }
 closedir(d); return found;
}
static void refresh_btnstate(const struct ui_state*st,long long now_us){
 if(state_us&&now_us-state_us<50000) return;       /* 20 times a second: a press must show at once */
 state_us=now_us;
 /* once a second. 2 = on the bus but its MIDI input is hung (flag raised by the bridge) */
 { static int n; if(!(n++%20)){ ctl_present=controller_on_bus(); if(ctl_present&&!access("/run/rx3-flx6-hung",F_OK)) ctl_present=2; } }
 ledok=0;
 int f=open(UI_LEDS,O_RDONLY);
 if(f>=0){ ssize_t n=read(f,ledbuf,sizeof ledbuf); close(f);
  if(n==(ssize_t)sizeof ledbuf&&!memcmp(ledbuf,"RXL1",4)) ledok=1; }
 unsigned m=0;
 for(int i=0;i<NBUTTONS;i++){ const struct button*b=&buttons[i]; int on;
  switch(b->st){
   case ST_XFADER: on=st&&st->xfader_on; break;
   case ST_USB:    on=usb_present(b->channel); break;
   case ST_LED:    on = led_lit(b->led,b->channel); break;
  case ST_VINYL:  on=st&&(st->vinyl_on>>(b->channel-1)&1); break;
   case ST_WIFI:   on=g_wifi&&g_wifi->connected; break;
   default:        on=1; break;          /* not a toggle -> never dimmed */
  }
  if(on) m|=1u<<i; }
 btnstate=m;
}
/* ---- how a button looks ---------------------------------------------------------------------
 * Every button says three things: what it is (title, up to two lines), what it does or what state
 * it is in (a small second line that CHANGES with the state, so the screen explains itself), and
 * -- for a toggle -- whether it is on: a bright bar down the left edge plus the full colour when
 * on, a dark bar and a quarter-brightness body when off. Empty cells are not drawn at all; a row
 * of blank grey boxes read as broken buttons.
 * Text is ASCII only: glyphs are looked up one byte at a time. */
static void rbox(int x,int y,int w,int h,int r,uint32_t c){
 for(int yy=0;yy<h;yy++){
  int in=0;
  if(yy<r){int d=r-yy; while(in<r && (r-in)*(r-in)+d*d>r*r) in++;}
  else if(yy>=h-r){int d=yy-(h-r)+1; while(in<r && (r-in)*(r-in)+d*d>r*r) in++;}
  box(x+in,y+yy,w-2*in,1,c);
 }
}
static uint32_t shade(uint32_t c,int num,int den){
 unsigned r=(c>>16)&255,g=(c>>8)&255,b=c&255;
 r=r*num/den; g=g*num/den; b=b*num/den; if(r>255)r=255; if(g>255)g=255; if(b>255)b=255;
 return r<<16|g<<8|b;
}
/* Title (may contain one '\n') and the state-dependent second line for button i. */
static const char *btn_title(int i,int on){
 const struct button*b=&buttons[i];
 if(b->st==ST_USB) return b->channel==1?"USB 1":"USB 2";
 switch(b->key){
  case 0x4108: return "MASTER\nTEMPO";
  case 0x4107: return "TEMPO\nRANGE";
  case KEY_LOCAL_XFADER: return "CROSSFADER";
  case KEY_LOCAL_TUTORIAL: return "TUTORIAL\nCUELINE";
  case 0x206: return "MENU";
 }
 (void)on; return b->label;
}
static const char *btn_hint(int i,int on){
 const struct button*b=&buttons[i];
 if(b->st==ST_USB) return on?"hold 2 s to eject":"no stick";
 if(b->st==ST_WIFI){ static char w[24]; if(!on||!g_wifi) return "not connected";
  snprintf(w,sizeof w,"%.16s",g_wifi->cur); for(char*p=w;*p;p++) if((unsigned char)*p<32||(unsigned char)*p>126) *p='?';
  return w; }
 switch(b->key){
  case 0x201: return "choose USB / device";
  case 0x202: return "track library";
  case 0x203: return "tracks you tagged";
  case 0x204: return "playlists";
  case 0x205: return "find by name";
  case 0x20b: return "track details";
  case 0x206: return "hold for UTILITY";
  case 0x210: return "quick settings, wave colour";
  case 0x4108: return on?"key locked":"key follows tempo";
  case 0x4107: return "6 / 10 / 16 / WIDE";
  case 0x4104: return on?"jog scratches":"jog bends pitch";
  case KEY_LOCAL_XFADER: return on?"active":"bypassed (THRU)";
  case KEY_LOCAL_TUTORIAL: return "how to use it";
 }
 if(b->key==KEY_SHORTCUT&&b->label[0]) return "not available";
 return "";
}
static void drawbutton(int i,int down){
 const struct button*b=&buttons[i];
 if(!b->label[0]) return;                          /* a free cell: leave the background */
 int toggle=b->st!=ST_NONE, on=(btnstate>>i)&1, inert=(b->key==0);
 uint32_t body=b->color, tc=0xffffff, hc=0xb9c4cc, bar=0;
 if(toggle){
  bar = b->st==ST_USB ? 0xff5a4d : 0x3ee08a;       /* eject is red; everything else green = on */
  if(!on){ body=shade(body,1,4); tc=0x8b9196; hc=0x5f666c; bar=shade(bar,1,5); }
  /* no network is something to notice, not a dimmed "off" */
  if(b->st==ST_WIFI&&!on){ body=0x5a2420; tc=0xffffff; hc=0xffd9d4; bar=0xff5a4d; }
 }
 if(inert){ body=0x161d24; tc=0x596169; hc=0x444b52; }
 if(down&&!inert) body=shade(body,3,2)|0x202020;
 int x=b->x+5,y=b->y+5,w=b->w-10,h=b->h-10;
 rbox(x,y,w,h,12,shade(body,1,2));                 /* 1 px darker rim */
 rbox(x+1,y+1,w-2,h-2,11,body);
 box(x+12,y+2,w-24,1,shade(body,5,4)|0x101010);    /* highlight along the top edge */
 if(toggle) rbox(x+6,y+12,5,h-24,2,bar);
 const char *t=btn_title(i,on), *hint=btn_hint(i,on);
 const char *nl=strchr(t,'\n');
 int cx=b->x+b->w/2+(toggle?4:0), cy=b->y+b->h/2;
 int side=b->w<200, ts=side?19:22, hs=side?12:14;
 int hy = hint[0] ? (side?30:22) : 0;              /* room taken by the hint line */
 if(nl){
  char l1[32]; size_t n=(size_t)(nl-t); if(n>sizeof l1-1) n=sizeof l1-1; memcpy(l1,t,n); l1[n]=0;
  label(cx,cy-hy/2-ts/2-1,l1,ts,tc);
  label(cx,cy-hy/2+ts/2+1,nl+1,ts,tc);
 } else label(cx,cy-hy/2,t,ts,tc);
 if(hint[0]) label(cx,cy+(nl?ts/2:0)+hy/2+4,hint,hs,hc);
}

/* ---- everything around the buttons -------------------------------------------------------------
 * The canvas outside the player's picture: a dark vertical gradient instead of one flat colour, a
 * hairline frame around the player's picture so it reads as a screen set into a panel, and a small
 * caption over each side strip naming the deck it belongs to. Drawn once per chrome redraw. */
#define PHASE_CAP 106                 /* width of the caption area left of the blocks */
#define CHROME_BG_TOP 0x0c1218
#define CHROME_BG_BOT 0x121a23
static void chrome_background(void){
 for(int y=0;y<CANVAS_H;y++){
  unsigned t=(unsigned)y*255u/(CANVAS_H-1);
  unsigned r=(((CHROME_BG_TOP>>16)&255)*(255-t)+((CHROME_BG_BOT>>16)&255)*t)/255;
  unsigned g=(((CHROME_BG_TOP>>8)&255)*(255-t)+((CHROME_BG_BOT>>8)&255)*t)/255;
  unsigned b=((CHROME_BG_TOP&255)*(255-t)+(CHROME_BG_BOT&255)*t)/255;
  uint32_t c=r<<16|g<<8|b; uint32_t *row=frame+(size_t)y*1920;
  for(int x=0;x<CANVAS_W;x++) row[x]=c;
 }
 box(FB_X-2,FB_Y-2,FB_W+4,2,0x2a3743); box(FB_X-2,FB_Y+FB_H,FB_W+4,2,0x05080b);
 box(FB_X-2,FB_Y-2,2,FB_H+4,0x2a3743); box(FB_X+FB_W,FB_Y-2,2,FB_H+4,0x05080b);
 label(SIDE_W/2,FB_Y+26,"DECK 1",17,0x6f8496);
 label(CANVAS_W-SIDE_W/2,FB_Y+26,"DECK 2",17,0x6f8496);
 box(24,FB_Y+44,SIDE_W-48,1,0x24303a); box(CANVAS_W-SIDE_W+24,FB_Y+44,SIDE_W-48,1,0x24303a);
 /* signature: right strip, halfway between VINYL and WI-FI (amber text between two hairlines) */
 { int cx=CANVAS_W-SIDE_W/2, cy=(SIDEBTN_Y+2*130+SIDEBTN_H+WIFIBTN_Y)/2;
   box(cx-30,cy-20,60,1,0x3a2a1a); box(cx-30,cy+20,60,1,0x3a2a1a);
   label(cx,cy,"by feers77",16,0xc8873f); }
}
/* ---- phase meter: four beats per deck, the way the CDJ-3000 shows them ---------------------------
 * Two rows of four blocks, deck 1 above deck 2, each deck in its own colour. The block of the beat
 * being played is lit; when both decks light the same block they are in phase. beat = 1..4, or 0 for "no track / no grid" (row drawn empty).
 * `master` is the deck number that is tempo master (0 = none): its row label is highlighted.
 * Lives in the free cells of the bottom strip; the caller uploads rows PHASE_Y..PHASE_Y+PHASE_H. */
static void draw_phase(const int beat[2],int master){
 const int gap=10, lab=92, bw=(PHASE_W-lab-3*gap)/4, bh=(PHASE_H-gap)/2;
 for(int y=PHASE_Y;y<PHASE_Y+PHASE_H;y++){       /* restore the gradient under the meter */
  unsigned t=(unsigned)y*255u/(CANVAS_H-1);
  unsigned r=(((CHROME_BG_TOP>>16)&255)*(255-t)+((CHROME_BG_BOT>>16)&255)*t)/255;
  unsigned g=(((CHROME_BG_TOP>>8)&255)*(255-t)+((CHROME_BG_BOT>>8)&255)*t)/255;
  unsigned b=((CHROME_BG_TOP&255)*(255-t)+(CHROME_BG_BOT&255)*t)/255;
  uint32_t c=r<<16|g<<8|b; uint32_t *row=frame+(size_t)y*1920;
  for(int x=PHASE_X-PHASE_CAP;x<PHASE_X+PHASE_W;x++) row[x]=c;
 }
 label(PHASE_X-PHASE_CAP/2,PHASE_Y+PHASE_H/2-8,"PHASE",15,0x6f8496);
 label(PHASE_X-PHASE_CAP/2,PHASE_Y+PHASE_H/2+12,"4 beats",12,0x4b5a67);
 for(int d=0;d<2;d++){
  int y=PHASE_Y+d*(bh+gap);
  int ism=(master==d+1);
  rbox(PHASE_X,y,lab-gap,bh,8,0x18212a);
  if(ism) rbox(PHASE_X+4,y+6,4,bh-12,2,d?0x007dff:0xff7300);     /* tempo master: a bar in its colour */
  label(PHASE_X+(lab-gap)/2+(ism?3:0),y+bh/2,d?"DECK 2":"DECK 1",14,beat[d]?0xd5dde3:0x5f666c);
  for(int k=0;k<4;k++){
   int x=PHASE_X+lab+k*(bw+gap);
   int lit=(beat[d]==k+1);
   /* one colour per deck, every beat the same -- Cueline's / the CDJ-3000's phase meter colours
      (v2.c C_PHO #FF7300 and C_PHB #007DFF); a differently coloured first beat read as a fault */
   uint32_t dc = d ? 0x007dff : 0xff7300;
   uint32_t c = lit ? dc : (beat[d] ? shade(dc,1,6)+0x0c1014 : 0x161d24);
   rbox(x,y,bw,bh,8,shade(c,2,3));
   rbox(x+1,y+1,bw-2,bh-2,7,c);
   if(lit) box(x+10,y+2,bw-20,1,shade(dc,5,4)|0x303030);
  }
 }
}

/* ---- controller notice ---------------------------------------------------------------------------
 * With a controller on the bus: nothing. Without one: a red panel OVER the phase meter, which has
 * nothing to show anyway (no controller = no sound card = nothing plays), saying what is wrong and
 * what to do. Call after draw_phase. */
static void draw_controller_notice(int present){
 if(present==1) return;
 int x=PHASE_X-PHASE_CAP,y=PHASE_Y,w=PHASE_W+PHASE_CAP,h=PHASE_H;
 if(present==2){
  /* connected, but it has stopped taking our MIDI: only pulling its cable clears that */
  rbox(x,y,w,h,12,0x5a3a10);
  rbox(x+2,y+2,w-4,h-4,10,0xb36a1e);
  label(x+w/2,y+h/2-14,"UNPLUG AND RE-PLUG THE CONTROLLER",22,0xffffff);
  label(x+w/2,y+h/2+18,"its lights and meters stopped responding (controls still work)",14,0xffe9d0);
  return;
 }
 rbox(x,y,w,h,12,0x5a1410);
 rbox(x+2,y+2,w-4,h-4,10,0xb3261e);
 label(x+w/2,y+h/2-14,"CONNECT THE CONTROLLER",24,0xffffff);
 label(x+w/2,y+h/2+18,"DDJ-FLX6 not found: no control and no sound",14,0xffd9d4);
}

#define CHROME_PRIMS
#include "tutorial_panel.h"      /* its drawing, if TUT_DRAW */
#include "wifi_panel.h"          /* second pass: the panel's drawing, if WIFI_DRAW */

#endif /* CHROME_RENDER_H */
