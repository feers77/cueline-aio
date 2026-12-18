#ifndef WIFI_PANEL_H
#define WIFI_PANEL_H
/* wifi_panel.h -- the WI-FI settings panel: choose a network, type its password, connect, forget.
 *
 * Why it exists: the RX3 firmware has no Wi-Fi at all, and the deck has no keyboard and no way out
 * of the player to a console. When the board came up on a network it did not know (2026-12-05)
 * there was nothing the operator could do from the panel. This talks to LINUX (NetworkManager),
 * not to the firmware, and is drawn over the player's picture by the presenter.
 *
 * Three processes share one small state block, WIFI_SHM (root only, in RAM):
 *   touch-bridge   owns the UI half (open, screen, selection, the password being typed) and
 *                  posts commands;
 *   wifi-helper    owns the status half (networks, connection, messages) and runs nmcli -- the
 *                  only one that ever blocks on the network, so a slow scan cannot delay a touch
 *                  or a frame;
 *   gpu-present    only reads, and draws wifi_draw() over the player's rect while `open` is set.
 * The layout below is the single source for both the drawing and the hit test.
 *
 * Include after pi-controls.h. Define WIFI_DRAW (after chrome_render.h) for the drawing half.
 */
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define WIFI_SHM    "/dev/shm/rx3-wifi"
#define WIFI_MAGIC  0x57494632u
#define WIFI_MAXNET 24
#define WIFI_ROWS   7
#define WIFI_PWMAX  63                     /* WPA passphrase: 8..63 characters */
enum { WCMD_NONE, WCMD_SCAN, WCMD_CONNECT, WCMD_FORGET, WCMD_DISCONNECT };
enum { WSCR_LIST, WSCR_KEYS };
struct wifi_net { char ssid[33]; uint8_t signal, secured, saved, inuse, pad[3]; };
struct wifi_shm {
 uint32_t magic;
 /* ---- UI: written by the touch bridge ---- */
 uint32_t ui_gen;                          /* bumped on every change: the presenter redraws */
 uint8_t  open, screen, layer, pwlen;      /* layer: 0 lower, 1 upper (one shot), 2 symbols */
 int32_t  top, down;                       /* first visible row; action under the finger */
 char     sel[33];                         /* selected network, by name (the list reorders) */
 char     pw[WIFI_PWMAX+1];
 /* ---- command: written by the touch bridge, consumed by the helper ---- */
 uint32_t cmd_seq, cmd;
 char     cmd_ssid[33], cmd_pw[WIFI_PWMAX+1];
 /* ---- status: written by the helper ---- */
 uint32_t st_gen, cmd_ack, alive;          /* alive: counts while the helper runs */
 uint8_t  connected, busy, result, nnet;   /* result of the last command: 0 none, 1 ok, 2 failed */
 char     cur[33], ip[24], msg[96];
 struct wifi_net net[WIFI_MAXNET];
};
static struct wifi_shm *g_wifi;            /* NULL until wifi_map() succeeds */
static struct wifi_shm *wifi_map(void){
 int f=open(WIFI_SHM,O_RDWR|O_CREAT,0600); if(f<0) return 0;
 if(ftruncate(f,sizeof(struct wifi_shm))){ close(f); return 0; }
 struct wifi_shm *s=mmap(0,sizeof *s,PROT_READ|PROT_WRITE,MAP_SHARED,f,0); close(f);
 if(s==MAP_FAILED) return 0;
 if(s->magic!=WIFI_MAGIC){ memset(s,0,sizeof *s); s->magic=WIFI_MAGIC; }
 return g_wifi=s;
}

/* ---- layout (canvas coordinates; the panel covers the player's rect) ---- */
enum { WA_NONE, WA_CLOSE, WA_UP, WA_DOWN, WA_CONNECT, WA_FORGET, WA_DISCONNECT, WA_SCAN,
       WA_ROW=100, WA_KEY=200, WA_SHIFT=300, WA_SYM, WA_SPACE, WA_BKSP, WA_CANCEL, WA_KCONNECT };
#define WROW_X 180
#define WROW_Y 200
#define WROW_W 1400
#define WROW_P 96                          /* row pitch */
#define WROW_H 88
#define WKEY_X 180
#define WKEY_Y 370
#define WKEY_W 156
#define WKEY_H 112
static const char *const WIFI_KEYS[3][4]={
 {"1234567890","qwertyuiop","asdfghjkl.","zxcvbnm_-@"},
 {"1234567890","QWERTYUIOP","ASDFGHJKL.","ZXCVBNM_-@"},
 {"!@#$%^&*()","-_=+[]{};:","'\",.<>/?\\|","~`        "}};
static int wifi_rect(int a,int *x,int *y,int *w,int *h){
 switch(a){
  case WA_CLOSE:      *x=1560;*y=112;*w=180;*h=72; return 1;
  case WA_UP:         *x=1600;*y=200;*w=140;*h=324; return 1;
  case WA_DOWN:       *x=1600;*y=540;*w=140;*h=324; return 1;
  case WA_CONNECT:    *x=180; *y=960;*w=440;*h=116; return 1;
  case WA_FORGET:     *x=640; *y=960;*w=340;*h=116; return 1;
  case WA_DISCONNECT: *x=1000;*y=960;*w=360;*h=116; return 1;
  case WA_SCAN:       *x=1380;*y=960;*w=360;*h=116; return 1;
  case WA_SHIFT:      *x=180; *y=WKEY_Y+4*WKEY_H;*w=300;*h=WKEY_H; return 1;
  case WA_SYM:        *x=492; *y=WKEY_Y+4*WKEY_H;*w=260;*h=WKEY_H; return 1;
  case WA_SPACE:      *x=764; *y=WKEY_Y+4*WKEY_H;*w=576;*h=WKEY_H; return 1;
  case WA_BKSP:       *x=1352;*y=WKEY_Y+4*WKEY_H;*w=388;*h=WKEY_H; return 1;
  case WA_CANCEL:     *x=180; *y=960;*w=500;*h=116; return 1;
  case WA_KCONNECT:   *x=1240;*y=960;*w=500;*h=116; return 1;
 }
 if(a>=WA_ROW&&a<WA_ROW+WIFI_ROWS){ *x=WROW_X;*y=WROW_Y+(a-WA_ROW)*WROW_P;*w=WROW_W;*h=WROW_H; return 1; }
 if(a>=WA_KEY&&a<WA_KEY+40){ int k=a-WA_KEY; *x=WKEY_X+(k%10)*WKEY_W;*y=WKEY_Y+(k/10)*WKEY_H;*w=WKEY_W;*h=WKEY_H; return 1; }
 return 0;
}
static int wifi_in(int a,int px,int py){ int x,y,w,h; return wifi_rect(a,&x,&y,&w,&h)&&px>=x&&px<x+w&&py>=y&&py<y+h; }
static int wifi_hit(const struct wifi_shm *s,int px,int py){
 static const int L[]={WA_CLOSE,WA_UP,WA_DOWN,WA_CONNECT,WA_FORGET,WA_DISCONNECT,WA_SCAN};
 static const int K[]={WA_CLOSE,WA_SHIFT,WA_SYM,WA_SPACE,WA_BKSP,WA_CANCEL,WA_KCONNECT};
 if(s->screen==WSCR_LIST){
  for(unsigned i=0;i<sizeof L/sizeof L[0];i++) if(wifi_in(L[i],px,py)) return L[i];
  for(int i=0;i<WIFI_ROWS;i++) if(wifi_in(WA_ROW+i,px,py)) return WA_ROW+i;
 } else {
  for(unsigned i=0;i<sizeof K/sizeof K[0];i++) if(wifi_in(K[i],px,py)) return K[i];
  for(int i=0;i<40;i++) if(wifi_in(WA_KEY+i,px,py)) return WA_KEY+i;
 }
 return WA_NONE;
}
static const struct wifi_net *wifi_find(const struct wifi_shm *s,const char *ssid){
 if(!ssid[0]) return 0;
 for(int i=0;i<s->nnet&&i<WIFI_MAXNET;i++) if(!strncmp(s->net[i].ssid,ssid,32)) return &s->net[i];
 return 0;
}
/* what the three list buttons would do right now -- the drawing dims the ones that do nothing */
static int wifi_can(const struct wifi_shm *s,int a){
 const struct wifi_net *n=wifi_find(s,s->sel);
 switch(a){
  case WA_CONNECT:    return n&&!n->inuse&&!s->busy;
  case WA_FORGET:     return n&&n->saved&&!s->busy;
  case WA_DISCONNECT: return s->connected&&!s->busy;
  case WA_SCAN:       return !s->busy;
  case WA_KCONNECT:   return s->pwlen>=8;
 }
 return 1;
}
static void wifi_post(struct wifi_shm *s,int cmd,const char *ssid,const char *pw){
 memset(s->cmd_ssid,0,sizeof s->cmd_ssid); memset(s->cmd_pw,0,sizeof s->cmd_pw);
 strncpy(s->cmd_ssid,ssid,32); strncpy(s->cmd_pw,pw,WIFI_PWMAX);
 s->cmd=(uint32_t)cmd; s->cmd_seq++;
}
static void wifi_open(struct wifi_shm *s,int on){
 s->open=(uint8_t)on; s->screen=WSCR_LIST; s->top=0; s->down=0; s->layer=0;
 memset(s->pw,0,sizeof s->pw); s->pwlen=0;
 if(on){ memset(s->sel,0,sizeof s->sel); strncpy(s->sel,s->cur,32); if(!s->busy) wifi_post(s,WCMD_SCAN,"",""); }
 s->ui_gen++;
}
/* a touch landed on action `a` (touch bridge) */
static void wifi_act(struct wifi_shm *s,int a){
 s->down=a;
 if(a==WA_CLOSE){ wifi_open(s,0); return; }
 if(s->screen==WSCR_LIST){
  const struct wifi_net *n=wifi_find(s,s->sel);
  if(a==WA_UP){ s->top-=WIFI_ROWS-1; if(s->top<0) s->top=0; }
  if(a==WA_DOWN&&s->top+WIFI_ROWS<s->nnet) s->top+=WIFI_ROWS-1;
  if(a>=WA_ROW&&a<WA_ROW+WIFI_ROWS){ int i=s->top+a-WA_ROW;
   if(i<s->nnet){ memset(s->sel,0,sizeof s->sel); strncpy(s->sel,s->net[i].ssid,32); } }
  if(a==WA_SCAN&&wifi_can(s,a)) wifi_post(s,WCMD_SCAN,"","");
  if(a==WA_FORGET&&wifi_can(s,a)) wifi_post(s,WCMD_FORGET,s->sel,"");
  if(a==WA_DISCONNECT&&wifi_can(s,a)) wifi_post(s,WCMD_DISCONNECT,"","");
  if(a==WA_CONNECT&&wifi_can(s,a)){
   if(n->saved||!n->secured) wifi_post(s,WCMD_CONNECT,s->sel,"");
   else { s->screen=WSCR_KEYS; s->layer=0; s->pwlen=0; memset(s->pw,0,sizeof s->pw); }
  }
 } else {
  if(a>=WA_KEY&&a<WA_KEY+40){ int k=a-WA_KEY; char c=WIFI_KEYS[s->layer][k/10][k%10];
   if(c!=' '&&s->pwlen<WIFI_PWMAX){ s->pw[s->pwlen++]=c; s->pw[s->pwlen]=0; if(s->layer==1) s->layer=0; } }
  if(a==WA_SPACE&&s->pwlen<WIFI_PWMAX){ s->pw[s->pwlen++]=' '; s->pw[s->pwlen]=0; }
  if(a==WA_BKSP&&s->pwlen>0) s->pw[--s->pwlen]=0;
  if(a==WA_SHIFT) s->layer=(s->layer==1)?0:1;
  if(a==WA_SYM)   s->layer=(s->layer==2)?0:2;
  if(a==WA_CANCEL||(a==WA_KCONNECT&&wifi_can(s,a))){
   if(a==WA_KCONNECT) wifi_post(s,WCMD_CONNECT,s->sel,s->pw);
   memset(s->pw,0,sizeof s->pw); s->pwlen=0; s->screen=WSCR_LIST;
  }
 }
 s->ui_gen++;
}

#endif /* WIFI_PANEL_H */

/* The drawing half sits outside the guard: chrome_render.h includes this file twice, once at its
 * top (state, for the WI-FI button) and once at its end, when the drawing primitives exist. */
#if defined(WIFI_DRAW) && defined(CHROME_PRIMS) && !defined(WIFI_PANEL_DRAW)
#define WIFI_PANEL_DRAW
/* ---- drawing (presenter, preview): box/rbox/label/glyph_get/shade from chrome_render.h ---- */
/* left-aligned text, cut with ".." at maxw; bytes outside ASCII are shown as '?' (glyphs are
 * looked up one byte at a time) */
static void wtext(int x,int cy,const char *s,int size,uint32_t c,int maxw){
 char b[128]; size_t n=strlen(s); if(n>sizeof b-1) n=sizeof b-1;
 for(size_t i=0;i<n;i++) b[i]=((unsigned char)s[i]<32||(unsigned char)s[i]>126)?'?':s[i];
 b[n]=0;
 for(;;){
  int w=0; for(char *p=b;*p;p++){ glyph_t *g=glyph_get(size,(unsigned char)*p); if(g) w+=g->adv; }
  if(w<=maxw||n<4){ label(x+w/2,cy,b,size,c); return; }
  n--; b[n]=0; b[n-1]='.'; b[n-2]='.';
 }
}
static void wbtn(const struct wifi_shm *s,int a,const char *t,uint32_t col,int size){
 int x,y,w,h; if(!wifi_rect(a,&x,&y,&w,&h)) return;
 int en=wifi_can(s,a), dn=(s->down==a);
 uint32_t body=en?col:0x161d24, tc=en?0xffffff:0x545c64;
 if(dn&&en) body=shade(body,3,2)|0x202020;
 rbox(x+4,y+4,w-8,h-8,12,shade(body,1,2));
 rbox(x+5,y+5,w-10,h-10,11,body);
 box(x+16,y+6,w-32,1,shade(body,5,4)|0x101010);
 label(x+w/2,y+h/2,t,size,tc);
}
static void wifi_draw(const struct wifi_shm *s){
 char t[160];
 box(FB_X,FB_Y,FB_W,FB_H,0x0a0f14);
 box(FB_X,FB_Y+92,FB_W,2,0x24303a);
 wtext(184,FB_Y+48,"WI-FI",36,0xffffff,200);
 if(!s->alive)          wtext(340,FB_Y+48,"Wi-Fi service is not running",24,0xff8a7d,1180);
 else if(s->connected){ snprintf(t,sizeof t,"Connected to %.32s    %s",s->cur,s->ip); wtext(340,FB_Y+48,t,24,0x3ee08a,1180); }
 else                   wtext(340,FB_Y+48,"Not connected",24,0xff8a7d,1180);
 wbtn(s,WA_CLOSE,"CLOSE",0x1b4a5e,22);
 if(s->screen==WSCR_LIST){
  for(int i=0;i<WIFI_ROWS;i++){
   int k=s->top+i; if(k>=s->nnet||k>=WIFI_MAXNET) break;
   const struct wifi_net *n=&s->net[k];
   int x,y,w,h; wifi_rect(WA_ROW+i,&x,&y,&w,&h);
   int selx=!strncmp(n->ssid,s->sel,32);
   uint32_t bg=selx?0x1b4a5e:0x121a22;
   rbox(x,y,w,h,10,selx?0x3a86a8:0x1c2630);
   rbox(x+2,y+2,w-4,h-4,9,bg);
   wtext(x+28,y+h/2,n->ssid,28,0xffffff,760);
   if(n->inuse) wtext(x+820,y+h/2,"CONNECTED",18,0x3ee08a,150);
   else if(n->saved) wtext(x+820,y+h/2,"saved",18,0x9fb4c4,150);
   wtext(x+1000,y+h/2,n->secured?"password":"open",18,n->secured?0x9fb4c4:0xe6c15a,130);
   for(int b=0;b<4;b++){                    /* signal: four bars at 20/40/60/80 % */
    int bh=14+b*12, on=n->signal>=20+b*20;
    box(x+1190+b*26,y+h/2+24-bh,18,bh,on?0x3ee08a:0x2a3743);
   }
   snprintf(t,sizeof t,"%d%%",n->signal); wtext(x+1310,y+h/2,t,16,0x7f8f9c,70);
  }
  if(!s->nnet) label(WROW_X+WROW_W/2,WROW_Y+3*WROW_P,s->busy?"Searching for networks...":"No networks found. Press SCAN.",28,0x7f8f9c);
  snprintf(t,sizeof t,"%d-%d of %d",s->nnet?s->top+1:0,s->top+WIFI_ROWS<s->nnet?s->top+WIFI_ROWS:s->nnet,s->nnet);
  wbtn(s,WA_UP,"UP",0x1b4a5e,24); wbtn(s,WA_DOWN,"DOWN",0x1b4a5e,24);
  label(1670,532,t,13,0x7f8f9c);
  if(s->msg[0]) wtext(184,912,s->msg,24,s->result==2?0xff8a7d:(s->busy?0xe6c15a:0x9fe8c0),1550);
  else wtext(184,912,"Touch a network, then CONNECT.",22,0x7f8f9c,1550);
  wbtn(s,WA_CONNECT,"CONNECT",0x12623a,28); wbtn(s,WA_FORGET,"FORGET",0x7a2f2f,24);
  wbtn(s,WA_DISCONNECT,"DISCONNECT",0x7a2f2f,24); wbtn(s,WA_SCAN,s->busy?"WORKING...":"SCAN",0x1b4a5e,24);
 } else {
  snprintf(t,sizeof t,"Password for  %.32s",s->sel); wtext(184,228,t,26,0xd5dde3,1100);
  snprintf(t,sizeof t,"%d characters (8 to 63)",s->pwlen); wtext(1420,228,t,18,s->pwlen>=8?0x9fe8c0:0x7f8f9c,320);
  rbox(180,262,1560,88,10,0x3a86a8); rbox(182,264,1556,84,9,0x05080b);
  snprintf(t,sizeof t,"%s_",s->pw);
  { const char *p=t; size_t n=strlen(t); if(n>52) p=t+n-52;     /* long passwords: show the tail being typed */
    wtext(204,306,p,30,0xffffff,1510); }
  for(int k=0;k<40;k++){
   char c=WIFI_KEYS[s->layer][k/10][k%10]; if(c==' ') continue;
   int x,y,w,h; wifi_rect(WA_KEY+k,&x,&y,&w,&h);
   uint32_t body=(s->down==WA_KEY+k)?0x3a86a8:0x1a242e;
   rbox(x+4,y+4,w-8,h-8,10,shade(body,1,2)); rbox(x+5,y+5,w-10,h-10,9,body);
   char one[2]={c,0}; label(x+w/2,y+h/2,one,34,0xffffff);
  }
  wbtn(s,WA_SHIFT,s->layer==1?"SHIFT (ON)":"SHIFT",s->layer==1?0x12623a:0x1b4a5e,24);
  wbtn(s,WA_SYM,s->layer==2?"abc":"!#$",0x1b4a5e,26);
  wbtn(s,WA_SPACE,"SPACE",0x1a242e,22);
  wbtn(s,WA_BKSP,"DELETE",0x7a2f2f,24);
  wbtn(s,WA_CANCEL,"CANCEL",0x1b4a5e,26); wbtn(s,WA_KCONNECT,"CONNECT",0x12623a,28);
 }
}
#endif /* WIFI_DRAW */
