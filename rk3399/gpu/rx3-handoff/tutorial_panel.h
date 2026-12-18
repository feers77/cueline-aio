#ifndef TUTORIAL_PANEL_H
#define TUTORIAL_PANEL_H
/* tutorial_panel.h -- "TUTORIAL CUELINE": the on-screen guide to Cueline All in One (2 decks).
 *
 * Opened from the touch strip (bottom of the left strip, opposite WI-FI), drawn over the player's
 * rect by the presenter exactly like the WI-FI panel, and driven by touch alone: a chapter list
 * down the left, one page per chapter, PREVIOUS / NEXT along the bottom, CLOSE top right. Nothing
 * here talks to the firmware and the music keeps playing underneath.
 *
 * State is three bytes in TUT_SHM, owned by the touch bridge; the presenter only reads it.
 * The text is Spanish (the operator's language) and UTF-8 in this file: utext() decodes the
 * two-byte sequences, so accents work -- but nothing beyond U+00FF (no long dashes, no arrows).
 *
 * Include after pi-controls.h. Define TUT_DRAW and include after chrome_render.h for the drawing.
 */
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#define TUT_SHM   "/dev/shm/rx3-tutorial"
#define TUT_MAGIC 0x54555431u
#define TUT_PAGES 9
struct tut_shm { uint32_t magic, gen; uint8_t open, page, pad[2]; int32_t down; };
static struct tut_shm *g_tut;
static struct tut_shm *tut_map(void){
 int f=open(TUT_SHM,O_RDWR|O_CREAT,0600); if(f<0) return 0;
 if(ftruncate(f,sizeof(struct tut_shm))){ close(f); return 0; }
 struct tut_shm *s=mmap(0,sizeof *s,PROT_READ|PROT_WRITE,MAP_SHARED,f,0); close(f);
 if(s==MAP_FAILED) return 0;
 if(s->magic!=TUT_MAGIC){ memset(s,0,sizeof *s); s->magic=TUT_MAGIC; }
 return g_tut=s;
}
/* ---- layout (canvas coordinates; the panel covers the player's rect) ---- */
enum { TA_NONE, TA_CLOSE, TA_PREV, TA_NEXT, TA_PAGE=100 };
#define TUT_NAV_X 176
#define TUT_NAV_Y 214
#define TUT_NAV_W 330
#define TUT_NAV_P 86
#define TUT_NAV_H 78
#define TUT_CX    536                     /* content column */
#define TUT_CW    1208
static int tut_rect(int a,int *x,int *y,int *w,int *h){
 switch(a){
  case TA_CLOSE: *x=1560;*y=116;*w=184;*h=68; return 1;
  case TA_PREV:  *x=TUT_CX;*y=1002;*w=320;*h=86; return 1;
  case TA_NEXT:  *x=TUT_CX+TUT_CW-320;*y=1002;*w=320;*h=86; return 1;
 }
 if(a>=TA_PAGE&&a<TA_PAGE+TUT_PAGES){ *x=TUT_NAV_X;*y=TUT_NAV_Y+(a-TA_PAGE)*TUT_NAV_P;*w=TUT_NAV_W;*h=TUT_NAV_H; return 1; }
 return 0;
}
static int tut_hit(int px,int py){
 int x,y,w,h;
 for(int a=TA_CLOSE;a<=TA_NEXT;a++) if(tut_rect(a,&x,&y,&w,&h)&&px>=x&&px<x+w&&py>=y&&py<y+h) return a;
 for(int i=0;i<TUT_PAGES;i++) if(tut_rect(TA_PAGE+i,&x,&y,&w,&h)&&px>=x&&px<x+w&&py>=y&&py<y+h) return TA_PAGE+i;
 return TA_NONE;
}
static void tut_open(struct tut_shm *s,int on){ s->open=(uint8_t)on; s->down=0; if(on) s->page=0; s->gen++; }
static void tut_act(struct tut_shm *s,int a){
 s->down=a;
 if(a==TA_CLOSE){ tut_open(s,0); return; }
 if(a==TA_PREV&&s->page>0) s->page--;
 if(a==TA_NEXT){ if(s->page<TUT_PAGES-1) s->page++; else { tut_open(s,0); return; } }   /* NEXT on the last page = done */
 if(a>=TA_PAGE&&a<TA_PAGE+TUT_PAGES) s->page=(uint8_t)(a-TA_PAGE);
 s->gen++;
}
#endif /* TUTORIAL_PANEL_H */

#if defined(TUT_DRAW) && defined(CHROME_PRIMS) && !defined(TUTORIAL_PANEL_DRAW)
#define TUTORIAL_PANEL_DRAW
/* ---- the pages ---- */
struct tut_item { const char *h, *b; };
struct tut_page { const char *nav, *title, *sub; int art; struct tut_item it[6]; };
enum { ART_NONE, ART_PHASE, ART_MAP, ART_JOG, ART_LEDS };
static const struct tut_page TUT[TUT_PAGES]={
 {"Bienvenida","Cueline All in One","Dos decks, pantalla táctil y tu DDJ-FLX6",ART_NONE,{
  {"Qué es","Un reproductor de dos decks con la pantalla y el motor de un XDJ-RX3. La DDJ-FLX6 pone los controles y el sonido."},
  {"La pantalla","Al centro está el player. Alrededor, los botones Cueline: arriba, abajo y a los lados."},
  {"Todo es táctil","Toca los botones del borde y también la pantalla del player: listas, pestañas y ajustes responden al dedo."},
  {"Cómo usar este tutorial","Elige un capítulo a la izquierda o avanza con SIGUIENTE. CERRAR vuelve al player. La música nunca se detiene."}}},
 {"Primeros pasos","Primeros pasos","De cero a sonar en cinco pasos",ART_NONE,{
  {"Conecta la DDJ-FLX6","Por USB. Sin ella no hay control ni sonido: verás un aviso rojo arriba."},
  {"Inserta tu USB","Con música exportada desde rekordbox. El botón USB 1 o USB 2 se enciende cuando está listo."},
  {"Elige un track","Toca BROWSE o gira el selector de la controladora. Presiónalo para entrar a una carpeta."},
  {"Carga y dale PLAY","LOAD 1 o LOAD 2 en la controladora carga el track en ese deck. Luego PLAY."},
  {"Antes de sacar el USB","Mantén USB 1 o USB 2 presionado 2 segundos. Sácalo cuando el botón se apague."}}},
 {"Onda y zoom","La onda","Dibujada por GPU a 57 cuadros por segundo",ART_PHASE,{
  {"Zoom con el selector","En la pantalla de decks gira el selector: 5 niveles. El quinto es el más cercano."},
  {"La grilla","Línea roja: primer beat del compás. Líneas grises: los demás beats."},
  {"Colores","SHORTCUT, WAVEFORM COLOR: BLUE, RGB o 3BAND. Se aplica al cargar el siguiente track."},
  {"Medidor de fase","Arriba al centro, 4 bloques por deck. Mismo bloque encendido en ambos: decks en fase."},
  {"Cues y loops","Las marcas de cue, hot cue y las zonas de loop aparecen sobre la onda."}}},
 {"Botones touch","Botones touch","Lo que rodea a la pantalla",ART_MAP,{
  {"Arriba","SOURCE elige el USB. BROWSE abre la librería. INFO muestra detalles. MENU: mantenlo para UTILITY."},
  {"Abajo","TAG LIST, PLAYLIST, SEARCH y SHORTCUT (ajustes rápidos). En las esquinas, USB 1 y USB 2."},
  {"CROSSFADER","Apagado al encender: el crossfader no corta nada. Tócalo para activarlo."},
  {"Lados: uno por deck","MASTER TEMPO fija el tono. TEMPO RANGE cambia el rango del pitch. VINYL cambia el modo del jog."},
  {"Sistema","WI-FI abajo a la derecha. TUTORIAL abajo a la izquierda."}}},
 {"Controladora","La DDJ-FLX6","Tus manos van aquí",ART_JOG,{
  {"Jog en modo VINYL","Plato: scratch. Aro: acelerar o frenar para cuadrar el beat."},
  {"Jog en modo CDJ","VINYL apagado: todo el jog acelera o frena, sin scratch."},
  {"Cambiar VINYL","SHIFT + JOG CUTTER en la controladora, o el botón VINYL de la pantalla."},
  {"Ojo con JOG CUTTER","Sin SHIFT activa un modo propio de la controladora y el scratch deja de responder. Apágalo."},
  {"Aguja del jog","Da una vuelta por compás y apunta arriba en cada línea roja."},
  {"DECK 3 y DECK 4","Controlan los mismos decks 1 y 2. VIEW marca el track en TAG LIST."}}},
 {"Niveles","Niveles y sonido","Fuerte y limpio",ART_LEDS,{
  {"TRIM","Empieza al centro. Sube o baja hasta que la música llegue al cuarto LED."},
  {"Medidores de canal","Cinco LEDs: -12, -6, -1, +3 y +7 dB. El rojo sólo en los golpes más fuertes."},
  {"MASTER","La perilla al máximo es el nivel completo del player. Ajusta el volumen final en tu equipo."},
  {"Audífonos","CUE en cada canal elige qué escuchas. MIX mezcla cue y master. LEVEL es el volumen."}}},
 {"Mezclar","Mezclar","Dos tracks, un solo pulso",ART_NONE,{
  {"BEAT SYNC","Iguala tempo y fase con el otro deck. MASTER define qué deck manda."},
  {"A mano","Iguala el BPM con el pitch y corrige con el aro del jog mirando el medidor de fase."},
  {"TEMPO RANGE","6, 10, 16 o WIDE. Un rango chico da un ajuste más fino."},
  {"MASTER TEMPO","Encendido, el tono no cambia aunque muevas el tempo."},
  {"Loops y hot cues","LOOP IN y LOOP OUT marcan un loop. RELOOP/EXIT sale o vuelve. Los pads guardan y disparan hot cues."},
  {"BEAT FX","Elige efecto y canal, ajusta BEAT y LEVEL/DEPTH. La luz ON/OFF queda fija mientras está activo."}}},
 {"Wi-Fi","Wi-Fi","Para soporte y actualizaciones",ART_NONE,{
  {"El botón WI-FI","Verde con el nombre de la red: conectado. Rojo: sin red."},
  {"Conectarse","Toca WI-FI, elige una red y CONNECT. Si pide clave, escríbela con el teclado en pantalla."},
  {"Se acuerda sola","Las redes guardadas se reconectan al encender. FORGET borra una red."},
  {"Dirección IP","Aparece arriba en el panel Wi-Fi. Sirve para dar soporte remoto."}}},
 {"Si algo falla","Si algo falla","Casi todo se arregla solo",ART_NONE,{
  {"Aviso rojo: CONNECT THE CONTROLLER","La DDJ-FLX6 no está conectada. Revisa el cable USB."},
  {"Aviso naranja: UNPLUG AND RE-PLUG","Luces y medidores se detuvieron. Con los decks en pausa se recupera solo, o reconecta el cable."},
  {"Sin sonido tras reconectar","Espera un minuto: el player se reinicia solo y vuelve el audio."},
  {"El scratch no responde","Apaga JOG CUTTER en la controladora y revisa que VINYL esté encendido."},
  {"No aparece el USB","Toca SOURCE y elige el USB. Debe tener librería de rekordbox."},
  {"Se pone lento","El equipo necesita ventilación. No tapes las rejillas."}}},
};
#define TC_BG     0x0a0f14
#define TC_CARD   0x111922
#define TC_RIM    0x1c2733
#define TC_TEXT   0xa9b8c4
#define TC_DIM    0x64727e
#define TC_ORANGE 0xff7300
#define TC_BLUE   0x007dff
#define TREG      0x1000                  /* size flag: the regular face (glyph_get), for body text */

/* ---- text: UTF-8 in, Latin-1 glyphs out, left aligned; returns the width ---- */
static int ucp(const unsigned char **p){
 unsigned c=*(*p)++;
 if((c==0xc2||c==0xc3)&&**p){ unsigned d=*(*p)++; return (int)(((c&0x1f)<<6)|(d&0x3f)); }
 if(c>=0x80){ while((**p&0xc0)==0x80) (*p)++; return '?'; }
 return (int)c;
}
static int uwidth(const char *s,int n,int size){
 const unsigned char *p=(const unsigned char*)s,*e=p+n; int w=0;
 while(p<e&&*p){ glyph_t *g=glyph_get(size,ucp(&p)); if(g) w+=g->adv; }
 return w;
}
static int utextn(int x,int cy,const char *s,int n,int size,uint32_t c){
 const unsigned char *p=(const unsigned char*)s,*e=p+n; int sz=size&0xfff,x0=x;
 while(p<e&&*p){ glyph_t *g=glyph_get(size,ucp(&p)); if(!g) continue;
  for(int y=0;y<g->h;y++)for(int i=0;i<g->w;i++){
   int px=x+g->left+i,py=cy+sz/3-g->top+y; unsigned a=g->bm[(size_t)y*g->w+i];
   if(px<0||px>=1920||py<0||py>=1200||!a) continue; uint32_t old=frame[py*1920+px],v=0;
   for(int k=0;k<3;k++){unsigned sh=k*8; v|=((((c>>sh)&255)*a+((old>>sh)&255)*(255-a))/255)<<sh;} frame[py*1920+px]=v; }
  x+=g->adv; }
 return x-x0;
}
static int utext(int x,int cy,const char *s,int size,uint32_t c){ return utextn(x,cy,s,(int)strlen(s),size,c); }
/* word-wrapped paragraph; draw=0 only counts. Returns the number of lines. */
static int uwrap(int x,int y,int maxw,const char *s,int size,uint32_t c,int lh,int draw){
 int lines=0; const char *p=s;
 while(*p){
  const char *brk=0,*q=p;
  while(*q){
   const char *sp=strchr(q,' '); int n=(int)((sp?sp:q+strlen(q))-p);
   if(uwidth(p,n,size)>maxw&&brk) break;
   brk=sp?sp:q+strlen(q); if(!sp) break; q=sp+1;
  }
  if(!brk) brk=p+strlen(p);
  if(draw) utextn(x,y+lines*lh,p,(int)(brk-p),size,c);
  lines++; p=brk; while(*p==' ') p++;
 }
 return lines;
}
static void tcircle(int cx,int cy,int r,uint32_t c){ rbox(cx-r,cy-r,2*r,2*r,r,c); }
static void tbtn(const struct tut_shm *s,int a,const char *t,uint32_t col,int en){
 int x,y,w,h; if(!tut_rect(a,&x,&y,&w,&h)) return;
 uint32_t body=en?col:0x141b22, tc=en?0xffffff:0x4a535b;
 if(s->down==a&&en) body=shade(body,3,2)|0x202020;
 rbox(x+3,y+3,w-6,h-6,14,shade(body,1,2)); rbox(x+4,y+4,w-8,h-8,13,body);
 box(x+18,y+5,w-36,1,shade(body,5,4)|0x101010);
 int tw=uwidth(t,(int)strlen(t),24); utext(x+(w-tw)/2,y+h/2,t,24,tc);
}
/* ---- the illustrations (right-hand column of the pages that have one) ---- */
static void art_phase(int x,int y){
 utext(x,y,"MEDIDOR DE FASE",15,TC_DIM);
 for(int d=0;d<2;d++) for(int k=0;k<4;k++){
  uint32_t dc=d?TC_BLUE:TC_ORANGE, c=(k==2)?dc:shade(dc,1,6)+0x0c1014;
  rbox(x+k*104,y+26+d*62,94,50,8,c);
 }
 utext(x,y+170,"Mismo bloque en ambos decks: en fase",16|TREG,TC_TEXT);
 utext(x,y+230,"GRILLA",15,TC_DIM);
 box(x,y+256,410,96,0x05080b);
 for(int k=0;k<9;k++){ int bx=x+14+k*48; if(k%4==1){ box(bx,y+262,3,26,0xf80000); box(bx,y+320,3,26,0xf80000); } else { box(bx,y+270,1,18,0xcecbce); box(bx,y+320,1,18,0xcecbce); } }
 for(int k=0;k<200;k++){ int hh=6+((k*37)%19)+((k/7)%3)*5; box(x+5+k*2,y+304-hh/2,2,hh,k%9<4?0x0057ea:(k%9<7?0xfe9b28:0xf7ebd5)); }
 utext(x,y+378,"Rojo: compás.  Gris: beat.",16|TREG,TC_TEXT);
}
static void art_map(int x,int y){
 int w=420,h=262; utext(x,y,"DÓNDE ESTÁ CADA COSA",15,TC_DIM);
 y+=22; rbox(x,y,w,h,10,0x05080b);
 const char *top[]={"SOURCE","BROWSE","","","","","INFO","MENU"};
 const char *bot[]={"USB 1","TAG","PLAYL.","XFADER","","SEARCH","SHORTC.","USB 2"};
 for(int k=0;k<8;k++){ int cw=w/8;
  if(top[k][0]){ rbox(x+k*cw+2,y+2,cw-4,24,4,0x1b4a5e); int tw=uwidth(top[k],9,9); utext(x+k*cw+(cw-tw)/2,y+14,top[k],9,0xffffff); }
  if(bot[k][0]){ int ww=(k==3)?2*cw:cw; rbox(x+k*cw+2,y+h-26,ww-4,24,4,(k==0||k==7)?0x7a2f2f:(k==3?0x12623a:0x1b4a5e)); int tw=uwidth(bot[k],9,9); utext(x+k*cw+(ww-tw)/2,y+h-14,bot[k],9,0xffffff); } }
 rbox(x+2*(w/8)+2,y+2,4*(w/8)-4,24,4,0x2a1a0a); utext(x+2*(w/8)+62,y+14,"FASE",9,TC_ORANGE);
 for(int sd=0;sd<2;sd++) for(int k=0;k<3;k++){ int bx=sd?x+w-36:x+2; rbox(bx,y+42+k*30,34,26,4,k==2?0x12623a:0x08699c); }
 rbox(x+2,y+h-64,34,32,4,0x1b4a5e); rbox(x+w-36,y+h-64,34,32,4,0x1b4a5e);
 utext(x+6,y+h-48,"TUT",9,0xffffff); utext(x+w-33,y+h-48,"WIFI",9,0xffffff);
 rbox(x+40,y+30,w-80,h-60,6,0x121a22); { int tw=uwidth("PLAYER",6,22); utext(x+(w-tw)/2,y+h/2,"PLAYER",22,0x3a4a58); }
 utext(x,y+h+26,"Lado izquierdo: deck 1.  Lado derecho: deck 2.",15|TREG,TC_TEXT);
}
static void art_jog(int x,int y){
 int cx=x+205,cy=y+190;
 tcircle(cx,cy,172,0x2a3743); tcircle(cx,cy,168,0x18222c);          /* rim */
 tcircle(cx,cy,128,0x05080b); tcircle(cx,cy,124,0x0f161d);          /* platter */
 box(cx-2,cy-124,4,40,0xff3030);                                    /* needle at the top = bar line */
 { int tw=uwidth("PLATO",5,24); utext(cx-tw/2,cy-12,"PLATO",24,0xffffff); tw=uwidth("scratch",7,17|TREG); utext(cx-tw/2,cy+20,"scratch",17|TREG,TC_TEXT); }
 { int tw=uwidth("ARO: acelerar / frenar",22,17|TREG); utext(cx-tw/2,cy+196,"ARO: acelerar / frenar",17|TREG,TC_TEXT); }
 { int tw=uwidth("Aguja arriba = línea roja",26,15|TREG); utext(cx-tw/2,cy-196,"Aguja arriba = línea roja",15|TREG,TC_DIM); }
}
static void art_leds(int x,int y){
 static const char *db[5]={"+7 dB","+3 dB","-1 dB","-6 dB","-12 dB"};
 static const char *say[5]={"sólo en golpes fuertes","aquí vive la música","","",""};
 static const uint32_t col[5]={0xff3a30,0xffa41c,0x3ee08a,0x3ee08a,0x3ee08a};
 utext(x,y,"MEDIDOR DE CANAL",15,TC_DIM);
 rbox(x,y+22,96,5*64+20,12,0x05080b);
 for(int k=0;k<5;k++){
  rbox(x+18,y+38+k*64,60,44,8,k==0?shade(col[k],1,4):col[k]);
  utext(x+120,y+52+k*64,db[k],22,0xffffff);
  if(say[k][0]) utext(x+120,y+78+k*64,say[k],15|TREG,TC_TEXT);
 }
}
static void tut_draw(const struct tut_shm *s){
 int pg=s->page<TUT_PAGES?s->page:0; const struct tut_page *P=&TUT[pg];
 /* background: a soft vertical gradient, an orange hairline under the header */
 for(int y=FB_Y;y<FB_Y+FB_H;y++){ unsigned t=(unsigned)(y-FB_Y)*255u/(FB_H-1);
  uint32_t c=((10+t*6/255)<<16)|((15+t*7/255)<<8)|(20+t*10/255); uint32_t *row=frame+(size_t)y*1920; for(int x=FB_X;x<FB_X+FB_W;x++) row[x]=c; }
 box(FB_X,FB_Y,FB_W,96,0x070b0f); box(FB_X,FB_Y+96,FB_W,2,TC_ORANGE); box(FB_X,FB_Y+98,FB_W,1,0x3a1c05);
 rbox(184,124,10,52,4,TC_ORANGE); rbox(198,124,10,52,4,TC_BLUE);
 int tw=utext(224,150,"CUELINE",42,0xffffff);
 utext(224+tw+22,142,"ALL IN ONE",18,TC_ORANGE); utext(224+tw+22,166,"2 DECKS  ·  TUTORIAL",15,TC_DIM);
 tbtn(s,TA_CLOSE,"CERRAR",0x1b4a5e,1);
 /* chapter list */
 for(int i=0;i<TUT_PAGES;i++){
  int x,y,w,h; tut_rect(TA_PAGE+i,&x,&y,&w,&h); int sel=(i==pg), dn=(s->down==TA_PAGE+i);
  rbox(x,y,w,h,12,sel?0x2b3a48:TC_RIM); rbox(x+1,y+1,w-2,h-2,11,sel?0x1c2936:(dn?0x18222c:TC_CARD));
  if(sel) rbox(x+8,y+14,5,h-28,2,TC_ORANGE);
  char n[4]; snprintf(n,sizeof n,"%d",i+1);
  tcircle(x+46,y+h/2,19,sel?TC_ORANGE:0x1f2b36); { int nw=uwidth(n,1,18); utext(x+46-nw/2,y+h/2,n,18,sel?0x000000:TC_TEXT); }
  utext(x+80,y+h/2,TUT[i].nav,21,sel?0xffffff:TC_TEXT);
 }
 /* the page */
 int cw=P->art?TUT_CW-470:TUT_CW;
 utext(TUT_CX,246,P->title,40,0xffffff);
 utext(TUT_CX+2,292,P->sub,20|TREG,TC_ORANGE);
 int y=326,n=0; while(n<6&&P->it[n].h) n++;
 for(int i=0;i<n;i++){
  int tx=TUT_CX+74, ww=cw-74-24;
  int lines=uwrap(tx,0,ww,P->it[i].b,19|TREG,0,26,0);
  int ch=50+lines*26+14;
  rbox(TUT_CX,y,cw,ch,12,TC_RIM); rbox(TUT_CX+1,y+1,cw-2,ch-2,11,TC_CARD);
  char num[4]; snprintf(num,sizeof num,"%d",i+1);
  tcircle(TUT_CX+38,y+34,19,i%2?TC_BLUE:TC_ORANGE); { int nw=uwidth(num,1,19); utext(TUT_CX+38-nw/2,y+34,num,19,0xffffff); }
  utext(tx,y+30,P->it[i].h,23,0xffffff);
  uwrap(tx,y+62,ww,P->it[i].b,19|TREG,TC_TEXT,26,1);
  y+=ch+10;
 }
 int ax=TUT_CX+TUT_CW-440, ay=336;
 if(P->art==ART_PHASE) art_phase(ax,ay);
 if(P->art==ART_MAP)   art_map(ax,ay);
 if(P->art==ART_JOG)   art_jog(ax,ay+20);
 if(P->art==ART_LEDS)  art_leds(ax+40,ay);
 /* navigation: previous / dots / next (on the last page NEXT closes) */
 tbtn(s,TA_PREV,"ANTERIOR",0x1b4a5e,pg>0);
 tbtn(s,TA_NEXT,pg<TUT_PAGES-1?"SIGUIENTE":"LISTO",pg<TUT_PAGES-1?0x12623a:TC_ORANGE&0xd06000,1);
 for(int i=0;i<TUT_PAGES;i++) tcircle(TUT_CX+TUT_CW/2-(TUT_PAGES-1)*14+i*28,1045,i==pg?7:4,i==pg?TC_ORANGE:0x2a3743);
}
#endif /* TUT_DRAW */
