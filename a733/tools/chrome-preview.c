/* chrome-preview.c -- draw the touch chrome on any machine and write it as a PPM, so button labels
 * and layout can be judged without the board.
 *   gcc -O1 -I/usr/include/freetype2 -o chrome-preview tools/chrome-preview.c -lfreetype
 *   ./chrome-preview out.ppm [btnstate-hex] [beat1] [beat2] [master]
 * The player's picture is left as a dark placeholder. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include "../rx3-handoff/pi-controls.h"
#define WIFI_DRAW
#define TUT_DRAW
#include "../rx3-handoff/chrome_render.h"
int main(int argc,char**argv){
 FT_Library ft;
 if(FT_Init_FreeType(&ft)||FT_New_Face(ft,"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",0,&face)){fprintf(stderr,"font\n");return 1;}
 FT_New_Face(ft,"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",0,&face_reg);
 frame=chrome;
 /* WIFI_PREVIEW=list|keys|off: fake Wi-Fi state, so the button and the panel can be judged here */
 static struct wifi_shm W; const char *wp=getenv("WIFI_PREVIEW");
 if(wp){ g_wifi=&W; W.alive=1; if(strcmp(wp,"off")){ W.connected=1; strcpy(W.cur,"Studio-5G"); strcpy(W.ip,"192.168.0.10"); }
  const char *nm[]={"Studio-5G","Studio-2G","Club Booth","Vecino_2.4","Guest","iPhone de DJ","HOTEL-LOBBY","Cafe","Red-9"};
  int sg[]={82,64,58,44,40,35,22,18,10};
  for(int i=0;i<9;i++){ strcpy(W.net[i].ssid,nm[i]); W.net[i].signal=(uint8_t)sg[i]; W.net[i].secured=(i!=4&&i!=6); W.net[i].saved=(i<2); W.net[i].inuse=(i==0&&W.connected); }
  W.nnet=9; strcpy(W.sel,"Club Booth");
  if(!strcmp(wp,"keys")){ W.screen=WSCR_KEYS; strcpy(W.pw,"Fiesta2026"); W.pwlen=10; } }
 chrome_background();
 btnstate = argc>2 ? (unsigned)strtoul(argv[2],0,16) : 0;
 for(int i=0;i<NBUTTONS;i++){ if(buttons[i].st==ST_NONE) btnstate|=1u<<i; }
 for(int i=0;i<NBUTTONS;i++) drawbutton(i,0);
 int beat[2]={argc>3?atoi(argv[3]):0, argc>4?atoi(argv[4]):0};
 draw_phase(beat,argc>5?atoi(argv[5]):0);
 draw_controller_notice(argc>6?atoi(argv[6]):1);
 box(FB_X,FB_Y,FB_W,FB_H,0x05070a);
 label(CANVAS_W/2,CANVAS_H/2,"XDJ-RX3 screen",40,0x26303a);
 if(wp&&strcmp(wp,"off")&&strcmp(wp,"button")) wifi_draw(&W);
 /* TUT_PREVIEW=N: the tutorial's page N (0-based) */
 if(getenv("TUT_PREVIEW")){ static struct tut_shm T; T.open=1; T.page=(uint8_t)atoi(getenv("TUT_PREVIEW")); tut_draw(&T); }
 FILE*f=fopen(argv[1],"wb"); fprintf(f,"P6\n1920 1200\n255\n");
 for(int i=0;i<1920*1200;i++){unsigned char p[3]={(chrome[i]>>16)&255,(chrome[i]>>8)&255,chrome[i]&255};fwrite(p,1,3,f);}
 fclose(f); return 0;
}
