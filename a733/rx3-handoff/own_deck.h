/* own_deck.h -- draw list for the WHOLE deck screen, own render (Cueline method, phase 2).
 *
 * Every element the firmware draws on the deck screen is drawn here from state, at canvas
 * 1920x1200, using layout_rx3.h rects (measured from scr_deck.png) and chrome_render.h's
 * box/label/glyph cache. No firmware fb is composed for this screen once the draw list is
 * complete and judged identical -- until then the presenter keeps the fb as fallback.
 *
 * State comes from the shared block (ui_state, /tmp/rx3-leds, shm wave+grid, StTrackInfo,
 * BeatFx table 0x43d670+0x68, play-state 0x3267238+deck*0x60+0x1610). The mock fills it by
 * hand from the dump; on the board a poller fills it read-only.
 */
#ifndef OWN_DECK_H
#define OWN_DECK_H

#include <math.h>
#include "layout_rx3.h"   /* chrome_render.h provided by the includer */

struct og_deck {
    int loaded;
    char title[128], key[16];
    int trackno;
    float remain_ms, dur_ms, pos_ms;
    float tempo_pct, bpm;
    int quantize, master, vinyl;
    unsigned hotcue_lit;      /* bitmask A..H */
    int fx_on, fx_ch, fx_time_ms, fx_bpm10, fx_beat, fx_quant;
    char fx_type[24];
    float wave_pos_ms, wave_win_ms, wave_per_ms, wave_ph_ms;
    const unsigned char *cols; unsigned ncols;   /* rekordbox cache, 4B/col; NULL = synth */
};

/* own text: freetype with a horizontal condense matrix. The firmware face is narrower than
 * DejaVu Sans Bold at the same cap height (measured: title cap 31 width 424 vs our cap 18 width
 * 514; big time cap 59 width 191). size = pixel size, sx = horizontal scale, x = CENTER. */
static void og_text(int x,int y,const char *s,int size,float sx,uint32_t c){
    if(FT_Set_Pixel_Sizes(face,0,size))return;
    FT_Matrix mx={ (FT_Fixed)(sx*65536), 0, 0, 65536 };
    FT_Set_Transform(face,&mx,NULL);
    int w=0;
    for(const unsigned char *p=(const unsigned char*)s;*p;p++){
        if(FT_Load_Char(face,*p,FT_LOAD_RENDER))continue;
        w+=face->glyph->advance.x>>6;
    }
    int penx=x-w/2;
    for(const unsigned char *p=(const unsigned char*)s;*p;p++){
        if(FT_Load_Char(face,*p,FT_LOAD_RENDER))continue;
        FT_GlyphSlot g=face->glyph;
        for(unsigned r=0;r<g->bitmap.rows;r++)for(unsigned cc=0;cc<g->bitmap.width;cc++){
            unsigned a2=g->bitmap.buffer[r*g->bitmap.width+cc];
            if(!a2)continue;
            int px2=penx+g->bitmap_left+cc, py2=y+r;   /* y = ink top */
            if(px2<0||px2>=1920||py2<0||py2>=1200)continue;
            uint32_t *d=&frame[py2*1920+px2];
            unsigned bg=*d;
            unsigned rr=((c>>16)&255)*a2/255+((bg>>16)&255)*(255-a2)/255;
            unsigned gg=((c>>8)&255)*a2/255+((bg>>8)&255)*(255-a2)/255;
            unsigned bb=(c&255)*a2/255+(bg&255)*(255-a2)/255;
            *d=(rr<<16)|(gg<<8)|bb;
        }
        penx+=g->advance.x>>6;
    }
    FT_Set_Transform(face,NULL,NULL);
}

static void og_wave(const struct og_deck *d,int rx,int ry,int rw,int rh){
    float t0=d->wave_pos_ms-d->wave_win_ms*0.5f;
    for(int x=0;x<rw;x++){
        float ms=t0+((float)x+0.5f)/rw*d->wave_win_ms;
        float lo,mid,hi,pk;
        if(d->cols&&d->ncols&&ms>=0&&ms<=d->dur_ms){
            float fi=ms/d->dur_ms*d->ncols; if(fi>d->ncols-1.001f)fi=d->ncols-1.001f;
            int i0=(int)fi; float fr=fi-i0; int i1=i0+1; if((unsigned)i1>=d->ncols)i1=d->ncols-1;
            const unsigned char *C=d->cols;
            lo=((1-fr)*C[i0*4+0]+fr*C[i1*4+0])/255.f;
            mid=((1-fr)*C[i0*4+1]+fr*C[i1*4+1])/255.f;
            hi=((1-fr)*C[i0*4+2]+fr*C[i1*4+2])/255.f;
            pk=((1-fr)*C[i0*4+3]+fr*C[i1*4+3])/255.f;
        }else{
            float beat=fmodf(ms,500.f)/500.f;
            pk=(ms<0||ms>d->dur_ms)?0:expf(-beat*6.f)*0.9f+0.12f;
            lo=pk*0.5f; mid=pk*0.8f; hi=pk*0.35f;
        }
        float l2=powf(lo,1.3f),m2=powf(mid,1.3f),h2=powf(hi,1.3f),tot=l2+m2+h2+1e-6f;
        int half=rh/2, env=(int)(pk*half*0.92f+0.5f);
        int ihm=(int)(env*(m2+h2)/tot+0.5f), ihh=(int)(env*h2/tot+0.5f);
        for(int dd=0;dd<=env&&dd<half;dd++){
            uint32_t col=dd<=ihh?LR_WAVE_HIGH:dd<=ihm?LR_WAVE_MID:LR_WAVE_LOW;
            frame[(ry+half-dd)*1920+rx+x]=col;
            if(dd)frame[(ry+half+dd)*1920+rx+x]=col;
        }
    }
    if(d->wave_per_ms>1.f){
        float k0=floorf((t0-d->wave_ph_ms)/d->wave_per_ms), k1=ceilf((t0+d->wave_win_ms-d->wave_ph_ms)/d->wave_per_ms);
        for(float k=k0;k<=k1;k++){
            int gx=(int)((d->wave_ph_ms+k*d->wave_per_ms-t0)/d->wave_win_ms*rw+0.5f);
            if(gx<0||gx>=rw)continue;
            uint32_t gc=(((int)k%4)==0)?LR_GRID_BAR:LR_GRID_BEAT;
            for(int y=0;y<rh;y++)frame[(ry+y)*1920+rx+gx]=gc;
        }
    }
    int phx=rw/2;
    for(int y=0;y<rh;y++)frame[(ry+y)*1920+rx+phx]=0x00FFFFFFu;
}

static void og_fmt_time(char *out,float ms){
    int t=(int)(ms/1000.f); if(t<0)t=0;
    sprintf(out,"%02d:%02d.%03d",t/60,t%60,(int)ms%1000);
}

static void og_deck_draw(const struct og_deck *d1,const struct og_deck *d2){
    /* remain bar (deck1): grey panel, stopwatch icon, REMAIN + HH:MM:SS, black progress line */
    box(LR_REMAIN_BAR,0x002A2A2A);
    for(int ang=0;ang<64;ang++){
        int ix=192+(int)(7*cosf(ang*0.0981748f)), iy=133+(int)(7*sinf(ang*0.0981748f));
        frame[iy*1920+ix]=0x00C0C0C0;
    }
    og_text(245,122,"REMAIN",16,1.0f,0x00FFFFFF);
    char tb[32]; int tt=(int)(d1->remain_ms/1000.f); if(tt<0)tt=0;
    sprintf(tb,"%02d:%02d:%02d",tt/3600,(tt/60)%60,tt%60);
    og_text(340,122,tb,16,1.0f,0x00FFFFFF);
    box(400,131,550,4,0x00000000);
    /* source boxes */
    box(LR_SRCBOX1,0x001A1A1A); box(LR_SRCBOX2,0x001A1A1A);
    og_text(283,180,"DECK 1",16,1.0f,0x00C0C0C0);
    og_text(283,220,d1->loaded?"USB1":"--",20,1.0f,0x00FFFFFF);
    og_text(283,270,d1->key,20,1.0f,0x00FFFFFF);
    og_text(283,330,"- -.- Bars",16,1.0f,0x00FF8C00);
    og_text(283,460,"DECK 2",16,1.0f,0x00C0C0C0);
    /* waves */
    og_wave(d1,LR_WAVE1);
    og_wave(d2,LR_WAVE2);
    /* hotcue rows */
    const char *hl="ABCDEFGH";
    for(int deck=0;deck<2;deck++){
        const struct og_deck *d=deck?d2:d1;
        int bx=deck?980:176, bw=deck?770:764;
        for(int row=0;row<2;row++)for(int i=0;i<4;i++){
            int idx=row*4+i, x=bx+i*(bw/4), y=740+row*40;
            box(x,y,bw/4-4,32,0x002A2A2A);
            char s[2]={hl[idx],0};
            og_text(x+bw/8,y+8,s,16,1.0f,(d->hotcue_lit>>idx&1)?0x0000E5FF:0x00C0C0C0);
        }
        og_text(bx+bw/2-40,724,"HOT CUE",14,1.0f,0x00808080);
    }
    /* info panels */
    for(int deck=0;deck<2;deck++){
        const struct og_deck *d=deck?d2:d1;
        int bx=deck?980:176, bw=deck?770:764;
        box(bx,824,bw,266,0x00000000);
        box(bx,824,bw,68,0x001A1A1A);
        og_text(bx+45,832,deck?"DECK 2":"DECK 1",16,1.0f,0x00C0C0C0);
        if(d->loaded){
            og_text(bx+60,832,"DECK",14,1.0f,0x00C0C0C0);
            char dn[4]; sprintf(dn,"%d",deck+1);
            og_text(bx+60,850,dn,26,0.72f,0x00FFFFFF);
            og_text(bx+150+(int)strlen(d->title)*7,842,d->title,42,0.55f,0x00FFFFFF);
            og_text(bx+55,909,"TRACK",14,1.0f,0x00808080);
            char no[8]; sprintf(no,"%02d",d->trackno);
            og_text(bx+55,927,no,40,0.70f,0x00FFFFFF);
            og_text(bx+55,984,"SINGLE",14,1.0f,0x00808080);
            og_text(bx+55,1019,"QUANTIZE",14,1.0f,0x00FF8C00);
            og_text(bx+55,1037,d->quantize?"1":"OFF",24,1.0f,0x00FF8C00);
            box(bx+120,909,95,26,0x00000000);
            box(bx+120,909,95,2,0x00FF8C00); box(bx+120,933,95,2,0x00FF8C00);
            box(bx+120,909,2,26,0x00FF8C00); box(bx+213,909,2,26,0x00FF8C00);
            og_text(bx+167,915,"A.HOT CUE",13,1.0f,0x00FF8C00);
            box(bx+120,978,95,26,0x00000000);
            box(bx+120,954,95,2,0x00FFFFFF); box(bx+120,954,95,2,0x00FFFFFF);
            box(bx+120,954,2,26,0x00FFFFFF); box(bx+213,954,2,26,0x00FFFFFF);
            og_text(bx+167,960,"AUTO CUE",13,1.0f,0x00FFFFFF);
            og_text(bx+270,909,"REMAIN",14,1.0f,0x00FFFFFF);
            og_text(bx+330,909,"/ TIME",14,1.0f,0x00808080);
            int t=(int)(d->remain_ms/1000.f); if(t<0)t=0;
            char big[16]; sprintf(big,"%02d:%02d",t/60,t%60);
            og_text(bx+300,928,big,60,0.60f,0x00FFFFFF);
            char ms[8]; sprintf(ms,".%03d",(int)d->remain_ms%1000);
            og_text(bx+400,960,ms,26,0.80f,0x00FFFFFF);
            og_text(bx+500,909,"TEMPO",14,1.0f,0x00808080);
            box(bx+560,906,52,24,0x00FF4500);
            og_text(bx+586,910,"10%",14,1.0f,0x00FFFFFF);
            char tp[16]; sprintf(tp,"%.2f%%",d->tempo_pct);
            og_text(bx+560,949,tp,26,0.72f,0x00FFFFFF);
            box(bx+635,904,120,75,0x00FFFFFF);
            box(bx+638,907,114,69,0x00000000);
            og_text(bx+660,910,"BPM",14,1.0f,0x00FFFFFF);
            char bp[16]; sprintf(bp,"%.1f",d->bpm);
            og_text(bx+695,929,bp,44,0.60f,0x00FFFFFF);
            for(int x=0;x<bw-130;x++){
                float ms2=(float)x/(bw-130)*d->dur_ms;
                float beat=fmodf(ms2,500.f)/500.f;
                float env=d->loaded?expf(-beat*6.f)*26+4:0;
                for(int y=0;y<(int)env;y++){
                    uint32_t col=y<3?0x00FFFFFF:y<(int)env-3?0x000057EA:0x00FE9B28;
                    frame[(1050-y)*1920+bx+120+x]=col;
                }
            }
            box(bx+120,1052,bw-130,3,0x00FFFFFF);
            static const uint32_t cuecols[8]={0x00FF4500,0x008B4513,0x008A2BE2,0x00008000,
                                              0x008A2BE2,0x00008000,0x008B4513,0x0008699c};
            for(int i2=0;i2<16;i2++)
                box(bx+10+i2*((bw-20)/16),1060,(bw-20)/16-2,14,cuecols[i2%8]);
            int phx=(int)(d->pos_ms/(d->dur_ms>0?d->dur_ms:1)*(bw-130));
            for(int y=1020;y<1052;y++)frame[y*1920+bx+120+phx]=0x00FFFFFF;
        }else{
            og_text(bx+200,900,"00:00.000",44,0.60f,0x00FFFFFF);
            og_text(bx+380,940,"Not Loaded.",26,0.72f,0x00FF2828);
        }
    }
    /* beat fx rail */
    box(LR_BEATFX,0x001A1A1A);
    og_text(1640,180,"BEAT FX",16,1.0f,0x00C0C0C0);
    box(1540,210,200,40,0x00000000);
    og_text(1640,220,d1->fx_type,24,1.0f,0x00FFFFFF);
    og_text(1640,270,"CH SELECT",14,1.0f,0x00808080);
    box(1540,290,200,36,d1->fx_on?0x0008699c:0x002A2A2A);
    char ch[8]; sprintf(ch,"%d",d1->fx_ch);
    og_text(1640,298,ch,20,1.0f,0x00FFFFFF);
    char ft[24]; sprintf(ft,"%.1f",d1->bpm);
    og_text(1600,340,ft,26,0.72f,0x00FFFFFF);
    og_text(1680,350,"BPM",14,1.0f,0x00808080);
    sprintf(ft,"%d",d1->fx_time_ms);
    og_text(1600,380,ft,22,1.0f,0x00FFFFFF);
    og_text(1670,388,"msec",14,1.0f,0x00808080);
    sprintf(ft,"%d",d1->fx_beat);
    og_text(1610,410,ft,20,1.0f,0x00FFFFFF);
    og_text(1660,416,"BEAT",14,1.0f,0x00808080);
    og_text(1640,440,"QUANTIZE",14,1.0f,0x00808080);
    /* zoom/grid: minus, ZOOM = black box with blue border+text, GRID grey */
    box(LR_ZOOMGRID,0x00000000);
    og_text(1545,596,"-",16,1.0f,0x00808080);
    box(1560,588,100,28,0x00000000);
    box(1560,588,100,2,0x0008699c); box(1560,614,100,2,0x0008699c);
    box(1560,588,2,28,0x0008699c); box(1658,588,2,28,0x0008699c);
    og_text(1610,594,"ZOOM",16,1.0f,0x0008699c);
    og_text(1700,596,"GRID",16,1.0f,0x00808080);
    /* status/fx: grey outer border; STATUS grey fill + black text; BEAT FX black + grey text */
    box(1530,640,220,60,0x00808080);
    box(1533,643,214,54,0x00000000);
    box(1533,643,107,54,0x008A8A8A);
    og_text(1586,660,"STATUS",18,1.0f,0x00000000);
    og_text(1690,660,"BEAT FX",18,1.0f,0x00808080);
}

#endif
