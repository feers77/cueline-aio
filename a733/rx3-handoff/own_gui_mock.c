/* own_gui_mock.c -- local CPU reference of the own full-GUI render (Cueline method, phase 2).
 *
 * Composes the deck screen on the canvas from state + layout_rx3.h, reusing chrome_render.h for
 * the strips/buttons (identical code the presenter uses). Wave here is a synth stand-in for the
 * rekordbox cache cols (cache lives on the board); grid/playhead use the ANLZ period/phase path.
 * Regions the firmware still owns are left as explicit fallback tiles, never guessed geometry.
 *
 * Build local: gcc -O2 -I/usr/include/freetype2 -o /tmp/own_gui_mock own_gui_mock.c -lfreetype -lm
 * Run: /tmp/own_gui_mock /tmp/own_deck.ppm
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#define RX3_ROOT_PATH "/root/rx3-rootfs"
#include <ft2build.h>
#include FT_FREETYPE_H
#include "layout_rx3.h"
#include "chrome_render.h"
#include "own_deck.h"

static FT_Library ft;
static void wave_band(int rx,int ry,int rw,int rh,float pos_ms,float dur_ms,float win_ms,
                      float per_ms,float ph_ms,float phead){
    float t0=pos_ms-win_ms*phead;
    for(int x=0;x<rw;x++){
        float ms=t0+((float)x+0.5f)/rw*win_ms;
        /* synth stand-in: kick every 500ms + hat noise, envelope shaped like a track */
        float beat=fmodf(ms,500.f)/500.f;
        float env=expf(-beat*6.f)*0.9f+0.12f+0.08f*sinf(ms*0.013f);
        if(ms<0||ms>dur_ms)env=0;
        float hi=env*0.35f, mid=env*0.75f;
        int half=rh/2;
        for(int d=0;d<half;d++){
            float f=(float)d/half;
            uint32_t col=0;
            if(f<=hi)col=LR_WAVE_HIGH; else if(f<=mid)col=LR_WAVE_MID; else if(f<=env)col=LR_WAVE_LOW;
            if(col){ frame[(ry+half-d)*1920+rx+x]=col; frame[(ry+half+d)*1920+rx+x]=col; }
        }
    }
    if(per_ms>1.f){
        float k0=floorf((t0-ph_ms)/per_ms), k1=ceilf((t0+win_ms-ph_ms)/per_ms);
        for(float k=k0;k<=k1;k++){
            int gx=(int)((ph_ms+k*per_ms-t0)/win_ms*rw+0.5f);
            if(gx<0||gx>=rw)continue;
            uint32_t gc=(((int)k%4)==0)?LR_GRID_BAR:LR_GRID_BEAT;
            for(int y=0;y<rh;y++)frame[(ry+y)*1920+rx+gx]=gc;
        }
    }
    int phx=(int)(phead*rw+0.5f);
    for(int y=0;y<rh;y++)frame[(ry+y)*1920+rx+phx]=LR_PLAYHEAD;
}

int main(int argc,char**argv){
    if(FT_Init_FreeType(&ft)||FT_New_Face(ft,"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",0,&face)){
        fprintf(stderr,"freetype init failed\n");return 1;
    }
    struct ui_state st; memset(&st,0,sizeof st);
    frame=canvas_cpu;
    box(0,0,1920,1200,LR_BG);
    /* firmware fb window: explicit fallback tile until our draw list covers the screen whole */
    box(FB_X,FB_Y,FB_W,FB_H,0x00000000);
    /* chrome strips + buttons, identical code to the presenter */
    refresh_btnstate(&st,0);
    for(int i=0;i<NBUTTONS;i++)drawbutton(i,0);
    /* full deck draw list from state (mock values read off scr_deck.png) */
    struct og_deck d1,d2; memset(&d1,0,sizeof d1); memset(&d2,0,sizeof d2);
    d1.loaded=1; strcpy(d1.title,"L'Arbre Des Contes (Original Mix)"); strcpy(d1.key,"Bbm");
    d1.trackno=1; d1.remain_ms=488000; d1.dur_ms=488000; d1.pos_ms=0;
    d1.tempo_pct=0; d1.bpm=120; d1.quantize=1; d1.master=1; d1.hotcue_lit=0;
    d1.fx_on=1; d1.fx_ch=1; d1.fx_time_ms=500; d1.fx_beat=1; strcpy(d1.fx_type,"DELAY");
    d1.wave_pos_ms=0; d1.wave_win_ms=4000; d1.wave_per_ms=500; d1.wave_ph_ms=31;
    d2.loaded=0; d2.bpm=0; d2.wave_pos_ms=0; d2.wave_win_ms=4000; d2.wave_per_ms=500; d2.wave_ph_ms=31;
    og_deck_draw(&d1,&d2);
    const char *out=argc>1?argv[1]:"/tmp/own_deck.ppm";
    FILE *f=fopen(out,"wb");
    if(!f){perror(out);return 1;}
    fprintf(f,"P6\n1920 1200\n255\n");
    for(int y=0;y<1200;y++)for(int x=0;x<1920;x++){
        uint32_t p=frame[y*1920+x];
        unsigned char rgb[3]={ (unsigned char)(p>>16), (unsigned char)(p>>8), (unsigned char)p };
        fwrite(rgb,1,3,f);
    }
    fclose(f);
    fprintf(stderr,"own_gui_mock: wrote %s\n",out);
    return 0;
}
