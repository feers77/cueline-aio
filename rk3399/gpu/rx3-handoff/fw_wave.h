/* fw_wave.h -- the scrolling waveform, drawn on the GPU from the firmware's own data.
 *
 * What the firmware does today (docs/WAVE-HOOK.md): every frame ui_PLAYMODE_Set clears an 892x444
 * RGB565 window, walks up to 1784 pixel columns calling ui_PlayMode_Wave_SetUpData{3Band,RGB,Blue},
 * each of which searches a column range for its tallest entry and writes up to 88 strided pixels,
 * then mirrors the top half onto the bottom. All of it on one CPU core, all of it for content that
 * the presenter then uploads as a texture and recolours.
 *
 * What this does instead, the way Cueline's HWBAND did on the CDJ:
 *   - the three column-draw functions return immediately (one instruction word each, patched in the
 *     running process only -- the binary on disk is never touched, and restarting the player or
 *     removing the gate restores stock);
 *   - the window clear is changed from black to a key colour nothing else on the screen uses;
 *   - the firmware still draws everything else it draws into that window -- beat ticks, cue and
 *     hot-cue marks -- and every other window on top of it;
 *   - the presenter's fragment shader paints the wave wherever the framebuffer shows the key.
 * So nothing of the firmware's can be covered: we only ever fill pixels the firmware left as key.
 *
 * The data and the position are the firmware's own, read from its memory at fixed addresses (it is
 * a non-PIE executable): the whole track's display-ready columns once per load, the play position
 * in milliseconds and the zoom every frame. No OCR, no per-track caches, no rekordbox parsing.
 *
 * Everything is gated by /root/pdj/rx3-gpu-on. Without the gate fww_tick() returns 0, nothing is
 * read or written, and the presenter draws exactly what it drew before this file existed.
 *
 * STATUS: written from static RE, NOT yet seen on the panel. The addresses must be confirmed live
 * with tools/wv-peek.py first; fww_patch() refuses to write unless every word it is about to
 * replace is exactly the stock word, so a different firmware build cannot be corrupted.
 */
#ifndef FW_WAVE_H
#define FW_WAVE_H

#include <dirent.h>

#define FWW_GATE        "/root/pdj/rx3-gpu-on"
#define FWW_COLS_MAX    540000u
#define FWW_TW          4096
#define FWW_LEVELS      6                 /* max-reduced by 1,2,4,8,16,32 */
#define FWW_DECK_ROWS   264               /* 132+66+33+17+9+5 = 262 rows worst case */
#define FWW_WIN_W       892
#define FWW_WIN_H       444
#define FWW_DECK_H      222
#define FWW_BEATS_MAX   24000

/* firmware addresses, see docs/WAVE-HOOK.md */
#define FWA_PMWD        0x05902198u       /* ui_PlayModeWaveData, +deck*0x2ee1c: ncols */
#define FWA_PMWD_STRIDE 0x2ee1cu
#define FWA_DISP        0x0449ff08u       /* ui_WaveDispData, 16 B/col */
#define FWA_CUE         0x03425308u       /* ui_WaveCueData, 16 B/col, flags at +0xc */
#define FWA_TRACKTIME   0x0551ab08u       /* ui_PlayTrackTime, +deck*0x10 +0xc = ms */
#define FWA_PLAYGROUP   0x032b2a88u       /* ui_PlayGroup, +deck*0xdc +0xc0 = zoom*100 */

#define FWW_BX_LR       0xe12fff1eu
static const struct { uint32_t addr, stock, patched; } FWW_PATCH[] = {
    { 0x0024af48u, 0xe92d0ff0u, FWW_BX_LR   },   /* ui_PlayMode_Wave_SetUpData3Band */
    { 0x0024d2f0u, 0xe92d4ff0u, FWW_BX_LR   },   /* ui_PlayMode_Wave_SetUpDataRGB   */
    { 0x0024d72cu, 0xe92d4ff0u, FWW_BX_LR   },   /* ui_PlayMode_Wave_SetUpDataBlue  */
    { 0x0024fed0u, 0xe3a01000u, 0xe3a01008u },   /* window clear: mov r1,#0 -> #8 (0x0808 = key) */
    /* last and optional (fww.npatch): the firmware's beat ticks, when we draw our own */
    { 0x0024b72cu, 0xe59fc3c0u, FWW_BX_LR   },   /* ui_PlayMode_Wave_SetUpHalfBeatData */
};
#define FWW_NPATCH_ALL ((int)(sizeof FWW_PATCH/sizeof FWW_PATCH[0]))
#define FWW_NPATCH (w->npatch)

struct fww_deck {
    uint32_t ncols, sig;
    int ready;                       /* columns uploaded and all three bands had a known colour */
    int hand;                        /* a hand is on the platter in vinyl mode (scratch / hold) */
    int rowoff[FWW_LEVELS];          /* first texture row of each level, relative to the deck */
    uint32_t pos_ms, zoom_raw;
    float ovs;                       /* 0.5 in ZOOM 5 (see fww_tick): the firmware's marks are drawn at twice their distance from the playhead */
    /* How this track was converted (the firmware's WAVEFORM COLOR setting at load time):
     * 0 = 3BAND, 1 = BLUE -- both drawn through an 8-entry palette, pal[] -- and 2 = RGB ("3
     * colour"), one band whose colour is carried per column. */
    int cmode; float pal[8][3];
    /* smooth play position (fww_clock): est_ms advances every presented frame at the measured
     * play rate and is pulled gently toward the firmware's millisecond counter */
    double est_ms, rate; uint32_t clk_last; long long clk_t, clk_tchg;
    struct { long long t; uint32_t p; } hist[64]; int hn, hi;       /* recent (time, position) samples */
    unsigned st_snaps, st_stalls; double st_maxerr, st_maxgap;      /* per-report statistics */
    int playing;                     /* the firmware's play-state word says "playing" (18) */
    /* the track's beat list, straight from ui_PlayModeWaveData (+0x0c count, +0x10 entries of
     * {u32 position ms, u32 type}); type 1 = first beat of a bar, 5 = any other beat, 2..4 = the
     * sub-beat ticks the firmware only draws zoomed in. Used by the phase meter. */
    uint32_t nbeats; int grid_off, has5;
    uint32_t beat_ms[FWW_BEATS_MAX]; uint8_t beat_type[FWW_BEATS_MAX];
};
struct fww {
    int fd, pid, patched, active, ph_fixed;
    int ledfd;                       /* the shim's LED table, for the PLAY light */
    int jogfd;                       /* /dev/shm/rx3-jog from the control bridge */
    int vinyl;                       /* bit d = deck d+1 in vinyl (jog) mode, as the firmware holds it; -1 unknown */
    int npatch, subpx;               /* subpx: sub-pixel scroll + our own beat ticks (RX3_FWW_SUBPX=0 off) */
    GLuint texb; uint8_t *packb;     /* beat ticks, same level layout as the wave texture, one byte */
    long long t_slow;
    struct fww_deck d[2];
    GLuint tex;
    uint8_t *raw, *cue, *pack;
    float win_x, win_y, ph_x;        /* window origin in fb pixels, playhead x inside the window */
    uint16_t palraw[8];              /* the firmware's 3BAND palette, RGB565 */
    uint16_t palblue[8];             /* its BLUE-mode palette (uiPlaymodeWaveColor) */
    float pal[8][3];                 /* what we draw for each entry */
    unsigned loads, foreign;
};

static int fww_rd(struct fww *w, uint32_t addr, void *buf, size_t n){
    return w->fd>=0 && pread(w->fd, buf, n, (off_t)addr)==(ssize_t)n;
}
static uint32_t fww_u32(struct fww *w, uint32_t addr){ uint32_t v=0; fww_rd(w,addr,&v,4); return v; }

static int fww_find_pid(void){
    DIR *d=opendir("/proc"); if(!d) return 0;
    struct dirent *e; int pid=0;
    while((e=readdir(d))){
        if(e->d_name[0]<'0'||e->d_name[0]>'9') continue;
        char p[64], c[32]={0}; snprintf(p,sizeof p,"/proc/%s/comm",e->d_name);
        int f=open(p,O_RDONLY); if(f<0) continue;
        ssize_t n=read(f,c,sizeof c-1); close(f);
        if(n>0 && !strncmp(c,"rbp-pi\n",7)){ pid=atoi(e->d_name); break; }
    }
    closedir(d); return pid;
}

/* 1 = every patch site holds its stock word, 2 = every site holds the patched word, 0 = anything
 * else (a different build, or half-applied): never write in that case. */
static int fww_patch_state(struct fww *w){
    int stock=0, pat=0;
    for(int i=0;i<FWW_NPATCH_ALL;i++){
        uint32_t v; if(!fww_rd(w,FWW_PATCH[i].addr,&v,4)) return 0;
        if(v!=FWW_PATCH[i].stock && v!=FWW_PATCH[i].patched) return 0;     /* not this build */
        if(i>=FWW_NPATCH) continue;              /* the optional site only has to be recognisable */
        if(v==FWW_PATCH[i].stock) stock++; else pat++;
    }
    return stock==FWW_NPATCH ? 1 : pat==FWW_NPATCH ? 2 : 3;   /* 3 = mixed but all recognised */
}
static void fww_patch(struct fww *w, int on){
    int st=fww_patch_state(w);
    if(!st){ if(on) fprintf(stderr,"gpu-present: fw-wave: patch sites do not match this firmware, leaving it alone\n"); return; }
    /* Every site is written every time, so a site a previous presenter patched and this one does
     * not use (the optional beat-tick one) is put back to stock rather than left behind.
     * Order: clear first when enabling, draw functions first when disabling -- the frame in
     * between is either stock or (key + no wave), never (black + no wave). */
    for(int k=0;k<FWW_NPATCH_ALL;k++){
        int i = on ? FWW_NPATCH_ALL-1-k : k;
        uint32_t v = (on && i<FWW_NPATCH) ? FWW_PATCH[i].patched : FWW_PATCH[i].stock, cur;
        if(fww_rd(w,FWW_PATCH[i].addr,&cur,4) && cur==v) continue;
        if(pwrite(w->fd,&v,4,(off_t)FWW_PATCH[i].addr)!=4)
            fprintf(stderr,"gpu-present: fw-wave: pwrite %#x: %s\n",FWW_PATCH[i].addr,strerror(errno));
    }
    w->patched = fww_patch_state(w)==2;
    fprintf(stderr,"gpu-present: fw-wave: firmware wave draw %s\n", w->patched?"OFF (GPU layer owns it)":"stock");
}

static void fww_close(struct fww *w){
    if(w->fd>=0){ if(w->patched) fww_patch(w,0); close(w->fd); }
    w->fd=-1; w->pid=0; w->patched=0; w->active=0;
    memset(w->d,0,sizeof w->d);
}

/* The firmware's 3BAND wave is drawn from an eight-entry palette (uiPlaymode3BandWaveColor
 * @0x4422f8), not three colours -- measured on a real track: the inner band is always entry 7
 * (cream), the middle band mostly entry 6 (dark orange) with 5, 4, 2, 3 and 1 on some columns, the
 * outer band entries 3 (blue), 2 (orange) and 1 (white). Each column carries which entry each of
 * its three bands uses, and we keep exactly that.
 *
 * What we DRAW for an entry is the approved look: the same continuous blue/orange/achromatic ->
 * Cueline remap the stable presenter's FS_FB applies to every wave pixel, evaluated once per
 * palette entry here instead of once per pixel on the GPU. RX3_FWW_NATIVE=1 skips the remap and
 * shows the firmware's own colours. */
static const uint16_t FWW_PAL_DEFAULT[8]={0x0000,0xffff,0xfd20,0x02bc,0xff9a,0xd6ff,0xb341,0xf75a};
#define FWA_PALETTE 0x004422f8u
static float fww_ss(float a,float b,float x){ float t=(x-a)/(b-a); t=t<0?0:t>1?1:t; return t*t*(3-2*t); }
/* RGB565 table -> what we draw. recolor = the approved Cueline remap (see above). */
static void fww_make_palette(const uint16_t *raw, float out[8][3], int recolor){
    static const float LOW[3]={0.0f,0.341f,0.918f}, MID[3]={0.996f,0.608f,0.157f}, HIGH[3]={0.969f,0.922f,0.835f};
    for(int i=0;i<8;i++){
        unsigned v=raw[i];
        float r=(float)((v>>11)<<3|(v>>13)), g=(float)(((v>>5)&63)<<2|((v>>9)&3)), b=(float)((v&31)<<3|((v>>2)&7));
        float p[3]={r/255.f,g/255.f,b/255.f};
        if(recolor){
            float mx=r>g?(r>b?r:b):(g>b?g:b), mn=r<g?(r<b?r:b):(g<b?g:b), d=mx>1?mx:1;
            float nr=r/d, ng=g/d, nb=b/d, chroma=1-mn/d;
            float wW=(mn/d)*fww_ss(120,190,mx);
            float wB=(nb-nr>0?nb-nr:0)*chroma;
            float wO=(nr-nb>0?nr-nb:0)*chroma*fww_ss(0.15f,0.35f,ng);
            float tot=wB+wO+wW;
            if(tot>0.05f){
                float k=fww_ss(8,72,mx);
                for(int c=0;c<3;c++) p[c]=p[c]*(1-k)+((wB*LOW[c]+wO*MID[c]+wW*HIGH[c])/tot)*k;
            }
        }
        out[i][0]=p[0]; out[i][1]=p[1]; out[i][2]=p[2];
    }
}
static void fww_set_palette(struct fww *w, const uint16_t *raw){
    for(int i=0;i<8;i++) w->palraw[i]=raw[i];
    fww_make_palette(raw,w->pal,getenv("RX3_FWW_NATIVE")==0);
}
static int fww_pal_index(const struct fww *w, uint32_t c565){
    for(int i=1;i<8;i++) if(w->palraw[i]==(c565&0xffff)) return i;
    return 0;                                   /* 0 = not a 3BAND colour */
}
static int fww_blue_index(const struct fww *w, uint32_t c565){
    for(int i=0;i<8;i++) if(w->palblue[i]==(c565&0xffff)) return i;
    return -1;
}
static const uint16_t FWW_PALBLUE_DEFAULT[8]={0x09f1,0x0af7,0x037f,0x0d5e,0x55be,0x757f,0x757f,0xcf3f};
#define FWA_PALBLUE 0x00442308u

static void fww_init(struct fww *w){
    memset(w,0,sizeof *w); w->fd=-1; w->vinyl=-1;
    w->win_x=190.f; w->win_y=47.f; w->ph_x=220.f;
    fww_set_palette(w,FWW_PAL_DEFAULT);
    memcpy(w->palblue,FWW_PALBLUE_DEFAULT,sizeof w->palblue);
    w->subpx = !(getenv("RX3_FWW_SUBPX") && !atoi(getenv("RX3_FWW_SUBPX")));
    w->npatch = w->subpx ? FWW_NPATCH_ALL : FWW_NPATCH_ALL-1;
    const char *e=getenv("RX3_FWW_WIN");       /* "x,y" of the wave window in fb pixels */
    if(e) sscanf(e,"%f,%f",&w->win_x,&w->win_y);
    if((e=getenv("RX3_FWW_PH"))){ w->ph_x=(float)atof(e); w->ph_fixed=1; }
    w->raw =malloc((size_t)FWW_COLS_MAX*16);
    w->cue =malloc((size_t)FWW_COLS_MAX*16);
    w->pack=malloc((size_t)FWW_TW*FWW_DECK_ROWS*4);
    w->packb=malloc((size_t)FWW_TW*FWW_DECK_ROWS);
    glGenTextures(1,&w->texb);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D,w->texb);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexImage2D(GL_TEXTURE_2D,0,GL_R8,FWW_TW,FWW_DECK_ROWS*2,0,GL_RED,GL_UNSIGNED_BYTE,NULL);
    glGenTextures(1,&w->tex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D,w->tex);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,FWW_TW,FWW_DECK_ROWS*2,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
    glActiveTexture(GL_TEXTURE0);
}

/* A cheap fingerprint of a deck's columns: the count plus 96 columns spread over the track. It
 * changes when a track is loaded and again when the firmware finishes converting it, so a reader
 * that caught the buffer half-filled reloads by itself. */
static uint32_t fww_sig(struct fww *w, int deck, uint32_t ncols){
    uint32_t h=2166136261u^ncols;
    if(!ncols) return h;
    for(int i=0;i<96;i++){
        uint32_t c=(uint32_t)(((uint64_t)ncols-1)*i/95), v[4]={0};
        fww_rd(w, FWA_DISP+(uint32_t)deck*FWW_COLS_MAX*16+c*16, v, 16);
        for(int k=0;k<4;k++) h=(h^v[k])*16777619u;
    }
    return h;
}

/* Read one deck's whole track and upload it as six stacked levels. Level 0 is one texel per
 * firmware column: R,G,B = the three band heights in firmware pixels, A = the three colour classes
 * (2 bits each) + bit6 loop-region background + bit7 grey background. Level L holds, per 2^L
 * columns, the entry with the largest height sum -- the same "tallest wins" rule the firmware
 * applies when one pixel covers several columns, but resolved ONCE here on fixed cell boundaries
 * instead of re-picked every frame on a sliding window, which is what made the firmware's own
 * wave flicker at wide zoom. */
/* fww_pack: w->raw / w->cue (16 B per column each) -> w->pack and the deck's level table.
 * Returns the number of texture rows, or 0 if the deck is not drawable. Split from the read so
 * tools/fww-test.c can feed it synthetic columns. */
static int fww_pack(struct fww *w, int deck, uint32_t ncols){
    struct fww_deck *D=&w->d[deck];
    memset(w->pack,0,(size_t)FWW_TW*FWW_DECK_ROWS*4);
    uint8_t *lv=w->pack; uint32_t n=ncols, lit=0, bad=0; int row=0;
    /* WHICH MODE was this track converted in? Decided from the data itself, not from the setting
     * (the setting may have changed since the load): every lit band colour in the 3BAND table ->
     * 3BAND; only band 0 lit and every colour in the BLUE table -> BLUE; only band 0 lit and
     * anything else -> RGB, whose colours are 3 bits per channel computed per column. */
    int is3=1, isB=1, single=1;
    for(uint32_t c=0;c<ncols;c+=7){
        const uint8_t *r=w->raw+(size_t)c*16; uint32_t col[3]; memcpy(col,r+4,12);
        if(r[1]|r[2]) single=0;
        for(int b=0;b<3;b++) if(r[b] && !fww_pal_index(w,col[b])) is3=0;
        if(r[0] && fww_blue_index(w,col[0])<0) isB=0;
    }
    D->cmode = is3 ? 0 : (single && isB) ? 1 : single ? 2 : -1;
    if(D->cmode==0) memcpy(D->pal,w->pal,sizeof D->pal);
    if(D->cmode==1) fww_make_palette(w->palblue,D->pal,getenv("RX3_FWW_NATIVE")==0);
    /* texel: R,G,B = band heights 0..127 (bit 7 of each = one bit of the third 3-bit field),
     * A = field 0 | field 1 << 3 | loop background << 6 | grey background << 7.
     * The three 3-bit fields are the bands' palette indices in 3BAND; in BLUE field 0 is band
     * 0's index into the BLUE table; in RGB they are band 0's red, green and blue. */
    for(uint32_t c=0;c<ncols;c++){
        const uint8_t *r=w->raw+(size_t)c*16; uint32_t col[3]; memcpy(col,r+4,12);
        uint8_t fl=w->cue[(size_t)c*16+0xc]; int k[3]={1,1,1}; uint8_t h[3]={r[0],r[1],r[2]};
        if(D->cmode==0){
            for(int b=0;b<3;b++){ k[b] = r[b] ? fww_pal_index(w,col[b]) : 1; if(!k[b]){ bad++; k[b]=1; } }
        } else if(D->cmode==1){
            int i=fww_blue_index(w,col[0]); if(i<0){ if(r[0]) bad++; i=0; }
            k[0]=i; k[1]=k[2]=0; h[1]=h[2]=0;
        } else {
            unsigned v=col[0]&0xffff;            /* 565 holding 3 bits a channel: r<<13, g<<8, b<<2 */
            k[0]=(int)((v>>13)&7); k[1]=(int)((v>>8)&7); k[2]=(int)((v>>2)&7); h[1]=h[2]=0;
        }
        uint8_t a=(uint8_t)(k[0]|k[1]<<3);
        if(fl&0x0a) a|=0x40; else if(fl&0x04) a|=0x80;
        if(r[0]|r[1]|r[2]) lit++;
        for(int b=0;b<3;b++) lv[c*4+b]=(uint8_t)((h[b]>127?127:h[b])|((k[2]>>b)&1)<<7);
        lv[c*4+3]=a;
    }
    /* Beat ticks: one byte per column in the same layout. 3 = first beat of the bar (red, tall),
     * 1 = any other beat (grey, short); the reduced levels keep the larger, so a bar line always
     * wins over the beats it shares a cell with. Column of a beat = (ms + grid offset) * 150 / 1000,
     * the firmware's own arithmetic. */
    uint8_t *lb=w->packb; memset(lb,0,(size_t)FWW_TW*FWW_DECK_ROWS);
    for(uint32_t i=0;i<D->nbeats;i++){
        long ms=(long)D->beat_ms[i]+D->grid_off; if(ms<0) continue;
        uint32_t c=(uint32_t)((unsigned long)ms*150ul/1000ul); if(c>=ncols) continue;
        int t=D->beat_type[i]; uint8_t v = (t==1) ? 3 : ((D->has5 ? t==5 : (t>=2&&t<=4)) ? 1 : 0);
        if(v>lb[c]) lb[c]=v;
    }
    for(int L=0;L<FWW_LEVELS;L++){
        D->rowoff[L]=row;
        int rows=(int)((n+FWW_TW-1)/FWW_TW);
        if(L+1<FWW_LEVELS){
            uint8_t *nb=lb+(size_t)rows*FWW_TW;
            for(uint32_t i=0;i<(n+1)/2;i++){ uint8_t x=lb[2*i], y=(2*i+1<n)?lb[2*i+1]:0; nb[i]=x>y?x:y; }
            lb=nb;
            uint8_t *nx=lv+(size_t)rows*FWW_TW*4; uint32_t nn=(n+1)/2;
            for(uint32_t i=0;i<nn;i++){
                const uint8_t *p=lv+(size_t)i*8, *q=(2*i+1<n)?p+4:p;
                int sp=(p[0]&127)+(p[1]&127)+(p[2]&127), sq=(q[0]&127)+(q[1]&127)+(q[2]&127);
                const uint8_t *m=(sq>sp)?q:p;
                nx[i*4]=m[0]; nx[i*4+1]=m[1]; nx[i*4+2]=m[2];
                nx[i*4+3]=(uint8_t)((m[3]&0x3f)|((p[3]|q[3])&0xc0));
            }
            lv=nx; n=nn;
        }
        row+=rows;
    }
    if(D->cmode<0 || bad*50u>lit){
        w->foreign++;
        fprintf(stderr,"gpu-present: fw-wave: deck %d has colours of no known mode (%u of %u columns), leaving it to the firmware\n",deck,bad,lit);
        return 0;
    }
    fprintf(stderr,"gpu-present: fw-wave: deck %d colour mode %s\n",deck,D->cmode==0?"3BAND":D->cmode==1?"BLUE":"RGB");
    fprintf(stderr,"gpu-present: fw-wave: deck %d packed, %u columns (%.1f s), %u lit, %d texture rows\n",
            deck,ncols,ncols/150.0,lit,row);
    return row;
}
static void fww_load(struct fww *w, int deck, uint32_t ncols){
    struct fww_deck *D=&w->d[deck];
    D->ready=0; D->ncols=ncols; D->nbeats=0;
    if(!ncols || ncols>FWW_COLS_MAX) return;
    {   /* beats first: the phase meter wants them even for a deck whose wave we do not draw */
        struct { uint32_t ncols; int16_t goff; uint16_t pad; uint32_t flag, count; } hd;
        static uint32_t ent[FWW_BEATS_MAX*2];
        if(fww_rd(w,FWA_PMWD+(uint32_t)deck*FWA_PMWD_STRIDE,&hd,sizeof hd) && hd.count && hd.count<=FWW_BEATS_MAX
           && fww_rd(w,FWA_PMWD+(uint32_t)deck*FWA_PMWD_STRIDE+0x10,ent,(size_t)hd.count*8)){
            D->grid_off=hd.goff; D->has5=0;
            for(uint32_t i=0;i<hd.count;i++){ D->beat_ms[i]=ent[i*2]; D->beat_type[i]=(uint8_t)ent[i*2+1];
                                              if(D->beat_type[i]==5) D->has5=1; }
            D->nbeats=hd.count;
        }
    }
    if(!fww_rd(w, FWA_DISP+(uint32_t)deck*FWW_COLS_MAX*16, w->raw, (size_t)ncols*16)) return;
    if(!fww_rd(w, FWA_CUE +(uint32_t)deck*FWW_COLS_MAX*16, w->cue, (size_t)ncols*16)) memset(w->cue,0,(size_t)ncols*16);
    int row=fww_pack(w,deck,ncols);
    if(!row) return;
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D,w->tex);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,deck*FWW_DECK_ROWS,FWW_TW,row,GL_RGBA,GL_UNSIGNED_BYTE,w->pack);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D,w->texb);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,deck*FWW_DECK_ROWS,FWW_TW,row,GL_RED,GL_UNSIGNED_BYTE,w->packb);
    glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    glActiveTexture(GL_TEXTURE0);
    D->ready=1; w->loads++;
}

/* Which beat of the bar deck `deck` is on, 1..4, or 0 when there is no track or no grid. */
static int fww_beat(const struct fww *w, int deck){
    const struct fww_deck *D=&w->d[deck];
    if(w->fd<0 || !D->ncols || !D->nbeats) return 0;
    long pos=(long)D->pos_ms;
    uint32_t lo=0, hi=D->nbeats;                  /* last entry at or before the play position */
    while(lo<hi){ uint32_t m=(lo+hi)/2; if((long)D->beat_ms[m]+D->grid_off<=pos) lo=m+1; else hi=m; }
    if(!lo) return 0;                             /* before the first beat */
    uint32_t i=lo-1;
    if(!D->has5){ int t=D->beat_type[i]; return (t>=1&&t<=4)?t:0; }   /* types ARE the beat number */
    int n=0;
    for(;;){                                      /* count whole beats back to the bar's first */
        int t=D->beat_type[i];
        if(t==1||t==5) n++;
        if(t==1||!i||n>16) break;
        i--;
    }
    return n ? ((n-1)&3)+1 : 0;
}

/* The play position as something that can be drawn smoothly. The firmware's counter is whole
 * milliseconds and changes in 13-23 ms steps about 56 times a second, while we present 57.7
 * times a second: drawing it as it comes gives a wave that moves 0, 1, 1, 0, 1 pixels on
 * successive frames -- the "jumping". So: keep our own position, advance it every frame by the
 * measured play rate, and pull it toward the firmware's by a small fraction of the error (the
 * PosClock of deck_view.py, k = 0.12). A big error (seek, cue, load) snaps. No change for 80 ms
 * means paused: rate to zero and sit exactly on the firmware's value. */
/* DIRECT mode's step: go to the firmware's position, but over two or three frames rather than in
 * one -- the predicted position runs a few milliseconds ahead of the counter, so dropping straight
 * onto the counter at the moment of a pause or a vinyl stop made the wave twitch backwards by a
 * pixel or two. Half the remaining distance per frame is invisible as lag (under two frames) and
 * removes the twitch; anything further than a quarter of a second away is a jump, taken at once. */
static void fww_direct(struct fww_deck *D, uint32_t p, int hard){
    double e=(double)p-D->est_ms;
    if(hard || e>250.0 || e<-250.0) D->est_ms=p;
    else if(e>=0.0 || e<-40.0 || D->hand) D->est_ms += e*0.5;
    /* We are a little AHEAD of the counter -- the normal state at the instant of a pause, because
     * the predicted position leads the counter by up to one of its steps. Going back to it at once
     * is the backward twitch seen on pause and on a vinyl stop. Instead settle over about half a
     * second: if the deck is still moving (vinyl brake) the counter catches us up first and
     * nothing ever moves backwards; if it has stopped, a drift of a pixel or two over half a
     * second cannot be seen. */
    /* ...but NOT with a hand on the platter (vinyl scratch): there small backward steps are the
     * movement itself, and settling at 4 % a frame left the wave standing while the record was
     * pulled back slowly, then jumping once it was 40 ms behind (2026-12-05: "in vinyl the touch
     * is fine but the jog is not"). */
    else D->est_ms += e*0.04;
}
static void fww_clock(struct fww_deck *D, long long now){
    uint32_t p=D->pos_ms;
    double dt = D->clk_t ? (double)(now-D->clk_t)/1000.0 : 0.0;      /* ms of wall time */
    D->clk_t=now;
    double gap=(double)(now-D->clk_tchg)/1000.0;                     /* ms since the counter last moved */
    int moved = p!=D->clk_last;
    double step = (double)p-(double)D->clk_last;
    /* TWO MODES.
     * DIRECT: the wave is drawn exactly where the firmware says, nothing predicted. Used whenever
     * the deck is not in steady playback -- paused, cued, just loaded, being scratched or nudged,
     * braking in vinyl mode -- because there the hand or the platter decides the next position and
     * any prediction is wrong (an earlier version predicted 1x for 90 ms after ANY movement, so a
     * paused or braking wave ran on and came back, and a freshly loaded track showed wave left of
     * the playhead until PLAY).
     * PREDICT: steady playback. The firmware's counter is whole milliseconds in 13-23 ms steps, 56
     * times a second, against our 57.7 frames; drawn as it comes the wave moves 0,1,1,0,1 pixels.
     * So advance our own position every frame at the measured rate and pull it gently toward the
     * firmware's. Entered after 8 consecutive ordinary steps (~140 ms) with the PLAY light steady. */
    if(dt<0||dt>200||!D->playing){
        fww_direct(D,p,dt<0||dt>200); D->rate=0; D->hn=0; D->clk_last=p; if(moved) D->clk_tchg=now;
        return;
    }
    if(moved){
        int predict = D->hn>=8;
        /* THE FIRMWARE STALLS: every few seconds its GUI thread -- which writes this counter --
         * stops for 70-200 ms, then the counter jumps by exactly the time it missed, because the
         * audio never stopped. A step is therefore judged against the wall time it took: if it
         * matches playback at the rate we hold, it is ordinary however large it is, and the clock
         * sails straight through. */
        double dev=step-D->rate*gap; if(dev<0) dev=-dev;
        int ordinary = predict ? (dev<45.0) : (step>0.0&&step<60.0);
        if(predict && gap>60.0 && ordinary){ D->st_stalls++; if(gap>D->st_maxgap) D->st_maxgap=gap; }
        if(!ordinary){                       /* seek, cue, scratch, loop jump: back to DIRECT */
            if(predict) D->st_snaps++;
            D->hn=0; D->rate=0; fww_direct(D,p,0);
        } else {
            D->hist[D->hi].t=now; D->hist[D->hi].p=p; D->hi=(D->hi+1)&63; if(D->hn<64) D->hn++;
            /* RATE from a long baseline (up to 1.2 s), never from one step: one step observed
             * with our 17 ms sampling is noise of +-50 %. */
            /* ...but a long baseline is slow to notice that the deck has stopped being steady
             * (platter slowed by hand, pitch bend, vinyl brake): compare the last ~100 ms with
             * the rate we hold, and if they disagree by more than 30 % stop predicting now. */
            if(D->hn>=12){
                int k6=(D->hi-7)&63; double sp=(double)(now-D->hist[k6].t)/1000.0;
                if(sp>=60.0){
                    double r6=((double)p-(double)D->hist[k6].p)/sp, dd=r6-D->rate; if(dd<0) dd=-dd;
                    if(dd>0.30){ D->hn=0; D->rate=0; }
                }
            }
            if(D->hn>=8){
                int oldest=(D->hi-D->hn)&63, k=oldest;
                for(int n=0;n<D->hn;n++){ int j=(oldest+n)&63; if(now-D->hist[j].t<=1200000){ k=j; break; } }
                double span=(double)(now-D->hist[k].t)/1000.0;
                if(span>100.0){
                    double r=((double)p-(double)D->hist[k].p)/span;
                    if(r>-4.0&&r<4.0) D->rate = predict ? D->rate+(r-D->rate)*0.25 : r;
                }
            }
        }
        D->clk_last=p; D->clk_tchg=now; gap=0;
    } else if(gap>260.0){
        /* the PLAY light still says playing but the counter has not moved for longer than any
         * stall: treat as stopped until it moves again */
        D->rate=0; D->hn=0;
    }
    if(D->hn<8){ fww_direct(D,p,0); return; }      /* DIRECT until steady */
    D->est_ms += D->rate*dt;
    {
        /* The firmware's value was true when it changed, not now: compare against where it would
         * be by now, and close a small part of the gap each frame (time constant ~0.3 s). */
        double truth=(double)D->clk_last + D->rate*gap;
        double err=truth-D->est_ms;
        if(err>250.0||err<-250.0){ D->est_ms=truth; D->st_snaps++; }
        else D->est_ms += err*0.05;
        if(err<0) err=-err;
        if(err>D->st_maxerr) D->st_maxerr=err;
    }
    if(D->est_ms<0) D->est_ms=0;
}

/* Once a frame. Returns 1 when the GPU wave layer should be drawn this frame.
 * Reading is unconditional (the phase meter uses the position and the beat list, and reading a
 * process's memory changes nothing in it); WRITING -- the four patched words -- happens only
 * while the gate file exists. The slow part (gate, pid, new-track check) runs four times a
 * second; the per-frame part is one to three small preads. */
static int fww_tick(struct fww *w, long long now){
    if(now-w->t_slow>=250000){
        w->t_slow=now;
        int gate=access(FWW_GATE,F_OK)==0;
        if(w->fd>=0){                          /* did the player go away under us? */
            char p[64]; snprintf(p,sizeof p,"/proc/%d/comm",w->pid);
            uint32_t probe;
            if(access(p,F_OK)||!fww_rd(w,FWW_PATCH[0].addr,&probe,4)){ close(w->fd); w->fd=-1; w->patched=0; w->active=0;
                memset(w->d,0,sizeof w->d); }
        }
        if(w->fd<0){
            static int skip; if(skip>0){ skip--; return 0; }
            int pid=fww_find_pid(); if(!pid){ skip=3; return 0; }
            char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid);
            w->fd=open(p,O_RDWR); if(w->fd<0){ skip=3; return 0; }
            w->pid=pid;
            int st=fww_patch_state(w);
            if(!st){ fprintf(stderr,"gpu-present: fw-wave: pid %d is not the firmware build this was written for\n",pid);
                     close(w->fd); w->fd=-1; skip=40; return 0; }
            w->patched = st==2;
            uint16_t pr[8];
            if(fww_rd(w,FWA_PALETTE,pr,sizeof pr) && pr[1] && pr[3]) fww_set_palette(w,pr);
            if(fww_rd(w,FWA_PALBLUE,pr,sizeof pr) && pr[7]) memcpy(w->palblue,pr,sizeof pr);
        }
        /* Vinyl mode, read the way UiGetPlayModeVinyl @0xfd3fc does it: *0x2685f2c -> +0x38
         * (StatWatcher) -> +0x0c / +0x10 (the two players) -> byte +0x2d bit 0. The shim keeps a
         * private copy that starts at "off" on every player start, so the touch button and the
         * FLX6 light could be inverted until the first press; publishing the firmware's own
         * value from here keeps them truthful without touching the shim. */
        {
            uint32_t base=fww_u32(w,0x02685f2cu), sw=base?fww_u32(w,base+0x38):0;
            uint32_t pa=sw?fww_u32(w,sw+0x0c):0, pb=sw?fww_u32(w,sw+0x10):0;
            uint8_t ba=0, bb=0;
            if(pa&&pb&&fww_rd(w,pa+0x2d,&ba,1)&&fww_rd(w,pb+0x2d,&bb,1)) w->vinyl=(ba&1)|(bb&1)<<1;
            else w->vinyl=-1;
        }
        int any=0, bad=0;
        for(int d=0;d<2;d++){
            uint32_t nc=fww_u32(w,FWA_PMWD+(uint32_t)d*FWA_PMWD_STRIDE);
            if(nc>FWW_COLS_MAX) nc=FWW_COLS_MAX;
            uint32_t sig=fww_sig(w,d,nc);
            if(sig!=w->d[d].sig){ w->d[d].sig=sig; fww_load(w,d,nc); }
            if(w->d[d].ready) any=1;
            if(w->d[d].ncols && !w->d[d].ready) bad=1;
        }
        /* Own the wave only with the gate on and while every loaded deck is one we can draw. A
         * deck we cannot draw (BLUE/RGB colours) hands the whole window back to the firmware: the
         * draw functions are shared by both decks, so it is all or nothing. */
        int want = gate && any && !bad;
        if(want!=w->patched) fww_patch(w,want);
        w->active = w->patched;
    }
    if(w->fd<0) return 0;
    uint32_t tt[8];
    if(!fww_rd(w,FWA_TRACKTIME,tt,sizeof tt)){ w->active=0; return 0; }
    w->d[0].pos_ms=tt[3]; w->d[1].pos_ms=tt[7];
    /* play state: base 0x3267238, +deck*0x60, +0x1610 (ComputePlayPosition's own test); 18 = playing */
    /* ...and the firmware's own PLAY light, which is the fast, unambiguous signal: steady (state 1)
     * while the deck plays, blinking (2) the moment it is paused or cued. Without it a pause looked
     * like the start of a stall and the wave ran on for the whole stall allowance before stopping
     * (reported: "pause is slow to stop the wave, play is instant"). Entry = 8 bytes at
     * 16 + (id*2 + deck)*8 of the shim's LED table; id 1 = PLAY. */
    unsigned char pl[16]; int have_led=0;
#ifdef UI_LEDS
    if(w->ledfd<=0) w->ledfd=open(UI_LEDS,O_RDONLY);
    if(w->ledfd>0 && pread(w->ledfd,pl,16,16+(1*2)*8)==16) have_led=1;
#endif
    unsigned char jogf[2]={0,0};
    if(w->jogfd<=0) w->jogfd=open("/dev/shm/rx3-jog",O_RDONLY);
    if(w->jogfd>0 && pread(w->jogfd,jogf,2,0)!=2){ jogf[0]=jogf[1]=0; }
    for(int d=0;d<2;d++){
        uint32_t st=0; fww_rd(w,0x03267238u+(uint32_t)d*0x60u+0x1610u,&st,4);
        int led_play = have_led ? (pl[d*8] && pl[d*8+1]==1) : 1;
        /* a hand on the jog top (flag published by the control bridge): not steady playback... */
        /* ...which only stops the deck in VINYL mode; with vinyl off a touched jog is a pitch bend
         * like the rim, and the deck goes on playing steadily */
        int hand = jogf[d] && (w->vinyl<0 || (w->vinyl>>d&1));
        w->d[d].hand=hand;
        w->d[d].playing=(st==18) && led_play && !hand;
    }
    /* LOAD TRACE: for 3 s after a deck's position jumps back to the start of a track (a load, a
     * cue to the top) log four times a second what we read and what we draw. A report of "wave left
     * of the playhead on a freshly loaded track, gone on PLAY" (2026-12-05, deck 1, occasional)
     * could not be reproduced in 21 scripted loads; this is what will show it next time. */
    { static uint32_t lastp[2]; static long long until[2], nextp[2];
      for(int d=0;d<2;d++){
          uint32_t p=w->d[d].pos_ms;
          if(p+500<lastp[d] && p<1000){ until[d]=now+3000000; nextp[d]=0;
              fprintf(stderr,"gpu-present: fw-wave: deck %d position %u -> %u ms\n",d+1,lastp[d],p); }
          lastp[d]=p;
      }
      fww_clock(&w->d[0],now); fww_clock(&w->d[1],now);
      for(int d=0;d<2;d++) if(now<until[d] && now>=nextp[d]){ nextp[d]=now+250000;
          fprintf(stderr,"gpu-present: fw-wave:   d%d pos=%u est=%.1f playing=%d ncols=%u ready=%d zoom=%u\n",
                  d+1,w->d[d].pos_ms,w->d[d].est_ms,w->d[d].playing,w->d[d].ncols,w->d[d].ready,w->d[d].zoom_raw); }
    }
    /* /run/rx3-fww-debug: one line per frame per deck with what the clock saw and what it decided,
     * to /tmp/fww-debug.log -- the only way to see a scroll complaint from outside this process */
    { static FILE *dbg; static int chk;
      if(!(chk++&63)){ int on=access("/run/rx3-fww-debug",F_OK)==0;
          if(on&&!dbg) dbg=fopen("/tmp/fww-debug.log","w"); if(!on&&dbg){ fclose(dbg); dbg=0; } }
      if(dbg) for(int d=0;d<2;d++) if(w->d[d].ncols)
          fprintf(dbg,"%lld d%d pos=%u est=%.1f rate=%.3f playing=%d hn=%d\n",now/1000,d+1,w->d[d].pos_ms,w->d[d].est_ms,w->d[d].rate,w->d[d].playing,w->d[d].hn); }
    if(!w->active) return 0;
    w->d[0].zoom_raw=fww_u32(w,FWA_PLAYGROUP+0xc0);
    w->d[1].zoom_raw=fww_u32(w,FWA_PLAYGROUP+0xdc+0xc0);
    /* ZOOM 5: one step closer than the firmware goes -- half a column per pixel, each column two
     * pixels wide with the heights interpolated between them. The firmware has no such step (it
     * recomputes its zoom every frame: a value written into ui_PlayGroup is gone within 50 ms), so
     * it is ours alone: the control bridge raises /dev/shm/rx3-zoom5 when the browse knob is
     * turned once more at the firmware's closest zoom, and here the zoom every reader below sees
     * is halved. What the firmware still draws in the window (cue and hot-cue marks) is placed
     * for ITS zoom, so the shader shows it at twice its distance from the playhead (ovs). */
    { int z5=!access("/dev/shm/rx3-zoom5",F_OK);
      for(int d=0;d<2;d++){ struct fww_deck *D=&w->d[d]; D->ovs=1.f;
        if(z5 && D->zoom_raw && D->zoom_raw<150){ D->zoom_raw/=2; D->ovs=0.5f; } } }
    /* Where the playhead sits in the window is a layout switch of the firmware's
     * (ui_PlayGroup+0x1d8, the test ui_PLAYMODE_Set makes): 0 = a quarter in (x 220), otherwise the
     * centre (x 0x1bc+2 = 446). Seen live on 2026-12-04: centre. RX3_FWW_PH pins it for testing. */
    if(!w->ph_fixed) w->ph_x = fww_u32(w,FWA_PLAYGROUP+0x1d8) ? 446.f : 220.f;
    return 1;
}

/* The uniforms for one deck: x = playhead position in window pixels, exactly as the firmware
 * computes it (trunc(ms*0.15/scale)) so our columns land on the same pixels as the beat ticks it
 * still draws; y = scale (columns per pixel); z = column count (0 = nothing to draw); w = level. */
static void fww_deck_uniforms(const struct fww_deck *D, float *v, int *lv, int subpx){
    double scale = D->zoom_raw ? D->zoom_raw/100.0 : 1.0;
    /* WAVE level: the smallest cell (2^L columns) not much finer than a pixel: 2^L >= scale/1.5.
     * It used to be 2^L >= scale, which is right at the whole zoom steps -- but with SYNC on the
     * firmware stretches one deck by the tempo ratio (zoom 102 at step 1, 203 at step 2, seen
     * 2026-12-05) and that deck then fell on the NEXT level: cells twice as coarse as the other
     * deck's, so its wave was drawn at half the resolution and its grid looked different. */
    int L=0; while(L<FWW_LEVELS-1 && (double)(1<<L)*1.5<scale) L++;
    v[0]= subpx ? (float)(D->est_ms*0.15/scale) : (float)(unsigned)((double)D->pos_ms*0.15/scale);
    v[1]=(float)scale;
    v[2]=D->ready ? (float)D->ncols : 0.f;
    v[3]=(float)(1<<L);
    *lv=D->rowoff[L];
}
/* TICK level, chosen separately: the largest cell NOT wider than a pixel (2^L <= scale), so a beat
 * is drawn in the very pixel its column falls in whatever the zoom -- the shader then looks at
 * every cell the pixel touches (at most three). With the wave's level a beat could sit anywhere
 * in a cell wider than the pixel and was drawn up to a pixel and a half early, differently for
 * the two decks: bar lines of synced decks not quite in line, one grid brighter than the other. */
static void fww_tick_level(const struct fww_deck *D, int *row, float *cellw){
    double scale = D->zoom_raw ? D->zoom_raw/100.0 : 1.0;
    int L=0; while(L<FWW_LEVELS-1 && (double)(2<<L)<=scale) L++;
    *row=D->rowoff[L]; *cellw=(float)(1<<L);
}

/* Fragment shader for the player's framebuffer with the wave layer under the key colour.
 * Inside the wave window a key pixel becomes wave; everything else passes through -- the
 * firmware's own beat ticks and cue marks included. Outside the window nothing changes.
 *
 * THE WHITE FLICKER. The player's picture is 1280 wide and is shown 1.25x larger, so one of its
 * pixels covers 1.25 panel pixels: sampled with NEAREST, a one-pixel beat tick is one panel pixel
 * wide at some scroll positions and two at others, and a thin white wave spike does the same. As
 * the wave scrolls every tick and spike changes width at its own moment, which reads as white
 * flashing. (LINEAR would fix the width and wash the hairlines out instead; the stable presenter's
 * four-tap repair cost half the frame rate.) Here each panel pixel takes the exact AREA it covers
 * along the scroll direction -- 0.8 of a source pixel, so at most two source columns, weighted by
 * how much of each it overlaps. Total brightness of a line is then the same at every scroll
 * position, so nothing flashes, and edges are as sharp as the geometry allows. Each of the two
 * columns is decided separately (key -> our wave for that column, otherwise the firmware's
 * pixel), so a tick over the wave blends with the wave, not with the key colour.
 * fww_opt.x = 0 turns the second column off (one tap, the old behaviour) for comparison.
 *
 * No else-if chains and highp throughout: this PowerVR compiler miscompiles chained else-if (see
 * the note above FS_FB in gpu-present.c). */
static const char *FS_FBW =
"#version 300 es\n"
/* FWW_LIN: compiled twice. 1 = the zoomed-out program (linear-light column mixing), used when both
 * decks show two or more columns a pixel; 0 = the zoomed-in one (heights interpolated). Two
 * programs, not a branch: with both paths in one shader the frame no longer fitted (this GPU
 * appears to run both sides), 1 late frame every 2 s at 1008 MHz. fww_variant() makes the second. */
"#ifndef FWW_LIN\n"
"#define FWW_LIN 0\n"
"#endif\n"
"precision highp float;\n"
"precision highp int;\n"
"uniform sampler2D tex;\n"
"uniform sampler2D wv;\n"
"uniform sampler2D bt;\n"          /* beat ticks, same layout as wv */
"uniform vec4 fww_win;\n"          /* x, y, playhead x, deck height -- fb pixels */
"uniform vec4 fww_d0;\n"           /* pos_px, scale, ncols, cell size */
"uniform vec4 fww_d1;\n"
"uniform vec2 fww_row;\n"
"uniform vec2 fww_ov;\n"           /* per deck: 1, or 0.5 in ZOOM 5 = firmware marks at twice their distance from the playhead */
"uniform vec4 fww_tk;\n"           /* ticks: first row of their level per deck (x,y), cell width per deck (z,w) */          /* first texture row of the chosen level, per deck */
"uniform vec2 fww_opt;\n"          /* x: 1 = area-sample two columns, 0 = one; y: 1 = draw our beat ticks */
"in vec2 v_uv;\n"
"out vec4 frag;\n"
"uniform vec3 fww_pal[16];\n"      /* colour drawn for each palette entry: deck 1 = 0..7, deck 2 = 8..15 */
"uniform vec2 fww_cm;\n"           /* per deck: 1 = RGB mode (colour carried in the column), 0 = palette */
"const vec3 BG_LOOP = vec3(0.388,0.173,0.0);\n"    /* firmware 0x6160 */
"const vec3 BG_GREY = vec3(0.192,0.188,0.192);\n"  /* firmware 0x3186 */
"vec3 pal(float c){ return fww_pal[int(c+0.5)]; }\n"   /* c already includes the deck's offset */
"vec4 cell(float i, float row0){\n"
"  float r = floor(i/4096.0);\n"
"  return texelFetch(wv, ivec2(int(i-r*4096.0), int(row0+r)), 0);\n"
"}\n"
"float cov(float h, float d){ return clamp((h-d)*1.25+0.5,0.0,1.0)*step(0.5,h); }\n"
/* One texel = one wave pixel: the column (or, zoomed out, the fixed cell of columns) under absolute
 * wave pixel idx. ONE fetch whatever the zoom: zoomed out, the cell size is the power of two at or
 * above the zoom, so a pixel's columns fall in one cell or straddle two, and we take the one its
 * first column is in -- a stable choice per pixel, where the firmware re-searched a sliding range
 * every frame. (An earlier version fetched both cells; that second fetch, twice per pixel, was a
 * large part of the frame time and bought nothing visible.) */
"vec4 colsample(float idx, vec4 D, float row0){\n"
"  float c0 = floor(D.y*idx + 0.5);\n"
"  if(idx < 0.0 || c0 >= D.z || D.z < 0.5) return vec4(0.0);\n"
"  return cell(floor(c0/D.w), row0);\n"
"}\n"
/* Colour at distance d from the centre line for the wave between two neighbouring pixels a and b,
 * u of the way from a to b. The HEIGHTS are interpolated (so the outline slides smoothly between
 * columns as the wave scrolls by fractions of a pixel) and the result is shaded once; palette and
 * background come from the taller of the two, so a silent neighbour cannot recolour a peak. */
"vec3 rgb3(float r, float g, float b){ vec3 v = vec3(r,g,b); return v*(36.0/255.0) + v*(1.0/255.0)*step(0.5,v); }\n"
"vec3 shadewave(vec4 a, vec4 b, float u, float d, float poff, float cm){\n"
"  vec3 va = floor(a.rgb*255.0+0.5), vb = floor(b.rgb*255.0+0.5);\n"
"  vec3 ta = step(127.5,va), tb = step(127.5,vb);\n"   /* top bits: the third 3-bit field */
"  va -= ta*128.0; vb -= tb*128.0;\n"
"  float fa = floor(a.a*255.0+0.5), fb2 = floor(b.a*255.0+0.5);\n"
"  float bgG = max(step(127.5,fa), step(127.5,fb2));\n"
"  fa -= step(127.5,fa)*128.0; fb2 -= step(127.5,fb2)*128.0;\n"
"  float bgL = max(step(63.5,fa), step(63.5,fb2));\n"
"  fa -= step(63.5,fa)*64.0; fb2 -= step(63.5,fb2)*64.0;\n"
"  float k1a = floor(fa/8.0), k1b = floor(fb2/8.0);\n"
"  float k0a = fa - k1a*8.0, k0b = fb2 - k1b*8.0;\n"
"  float k2a = ta.x + ta.y*2.0 + ta.z*4.0, k2b = tb.x + tb.y*2.0 + tb.z*4.0;\n"
"  float pick = step(va.x+va.y+va.z, vb.x+vb.y+vb.z - 0.5);\n"
"  vec3 h = mix(va, vb, u);\n"
/* Band 0's COLOUR is blended between the two columns like its height (a silent column lends no
 * colour). In BLUE and RGB the colour changes from column to column -- it IS the picture -- and
 * taking it from whichever column was taller made it flip as the wave slid by fractions of a pixel:
 * the faint blinking in those two modes. Bands 1 and 2 only exist in 3BAND, where their colours
 * barely vary, and keep the taller column's. */
"  float w0 = (va.x < 0.5) ? 1.0 : ((vb.x < 0.5) ? 0.0 : u);\n"
"  float h0 = min(h.x,88.0), h1 = min(h.x+h.y,88.0), h2 = min(h.x+h.y+h.z,88.0);\n"
"  vec3 o = vec3(0.0);\n"
"  o = mix(o, BG_GREY, bgG*step(d,88.0));\n"
"  o = mix(o, BG_LOOP, bgL*step(d,88.0));\n"
"  if(cm > 0.5){\n"                               /* RGB: one band, its own colour (3 bits a channel) */
"    o = mix(o, mix(rgb3(k0a,k1a,k2a), rgb3(k0b,k1b,k2b), w0), cov(h0,d));\n"
"  } else {\n"
"    o = mix(o, pal(mix(k2a,k2b,pick)+poff), cov(h2,d));\n"
"    o = mix(o, pal(mix(k1a,k1b,pick)+poff), cov(h1,d));\n"
"    o = mix(o, mix(pal(k0a+poff), pal(k0b+poff), w0), cov(h0,d));\n"
"  }\n"
"  return o;\n"
"}\n"
/* One column shaded on its own (no neighbour): half the decoding of shadewave. Used twice per pixel
 * when zoomed out; calling shadewave(a,a)/(b,b) for that decoded four columns a pixel and dropped
 * the presenter to 33 fps (2026-12-05). */
"vec3 shade1(vec4 a, float d, float poff, float cm){\n"
"  vec3 va = floor(a.rgb*255.0+0.5);\n"
"  vec3 ta = step(127.5,va);\n"
"  va -= ta*128.0;\n"
"  float fa = floor(a.a*255.0+0.5);\n"
"  float bgG = step(127.5,fa); fa -= bgG*128.0;\n"
"  float bgL = step(63.5,fa); fa -= bgL*64.0;\n"
"  float k1 = floor(fa/8.0), k0 = fa - k1*8.0, k2 = ta.x + ta.y*2.0 + ta.z*4.0;\n"
"  float h0 = min(va.x,88.0), h1 = min(va.x+va.y,88.0), h2 = min(va.x+va.y+va.z,88.0);\n"
"  vec3 o = mix(vec3(0.0), BG_GREY, bgG*step(d,88.0));\n"
"  o = mix(o, BG_LOOP, bgL*step(d,88.0));\n"
"  if(cm > 0.5){\n"
"    o = mix(o, rgb3(k0,k1,k2), cov(h0,d));\n"
"  } else {\n"
/* the band this row is in picks the palette entry FIRST, so one lookup instead of three (the lookups
 * were what kept this path a few frames a second short); only the outline is anti-aliased, the
 * borders between bands are hard -- they are inside the wave and nothing flashes there */
"    float k = mix(k2, k1, step(d,h1));\n"
"    k = mix(k, k0, step(d,h0));\n"
"    o = mix(o, pal(k+poff), cov(h2,d));\n"
"  }\n"
"  return o;\n"
"}\n"
/* the column c0 itself (program 0 picks its two columns before fetching, see main) */
"vec4 colat(float c0, vec4 D, float row0){\n"
"  if(c0 < 0.0 || c0 >= D.z || D.z < 0.5) return vec4(0.0);\n"
"  return cell(floor(c0/D.w), row0);\n"
"}\n"
"float iskey(vec3 p){ return step(abs(p.b-0.259),0.045)*step(p.r,0.07)*step(p.g,0.035); }\n"
/* beat tick code at absolute wave pixel i: 3 = bar line, 1 = beat, 0 = none (one fetch, same cell
 * rule as colsample) */
"float beatat(float i, vec4 D, vec2 T){\n"                       /* T = (first row, cell width) of the tick level */
"  float rnd = (D.y < 0.99) ? 0.001 : 0.5;\n"                   /* magnified: column c covers pixels [c/s, (c+1)/s) */
"  float c0 = floor(D.y*i + rnd);\n"
"  if(i < 0.0 || c0 >= D.z) return 0.0;\n"
"  float c1 = max(floor(D.y*(i+1.0) + rnd) - 1.0, c0);\n"      /* last column of this pixel */
"  float q0 = floor(c0/T.y), q1 = min(floor(c1/T.y), q0+2.0);\n"
"  float b = 0.0;\n"
"  for(float q = q0; q <= q1; q += 1.0){\n"
"    float r = floor(q/4096.0);\n"
"    b = max(b, floor(texelFetch(bt, ivec2(int(q-r*4096.0), int(T.x+r)), 0).r*255.0+0.5));\n"
"  }\n"
"  return b;\n"
"}\n"
/* tick colour (rgb) and coverage (a) at wave pixel i -- the firmware's geometry: bar line red, 2 px
 * wide, rows 5..22 from the top and bottom edge of the deck's band; other beats grey, 1 px, rows
 * 10..22, shown up to zoom 4 */
"vec4 tick(float i, float rr, vec4 D, vec2 T){\n"
"  float b0 = beatat(i, D, T);\n"
"  float b1 = beatat(i-1.0, D, T);\n"
"  vec4 t = vec4(0.0);\n"
/* fww_opt.y = 2 (RX3_FWW_FARTICKS=1): the beat ticks also beyond zoom 4, where the firmware drops
 * them -- dimmer, since there they are only a few pixels apart */
"  float tfar = step(4.001, D.y);\n"
"  if(b0 > 0.5 && b0 < 2.5 && rr >= 10.0 && (tfar < 0.5 || fww_opt.y > 1.5)) t = vec4(vec3(0.808,0.796,0.808)*(1.0-0.35*tfar),1.0);\n"
"  if(b0 > 2.5 || b1 > 2.5) t = vec4(0.973,0.0,0.0,1.0);\n"
"  return t;\n"
"}\n"
"void main(){\n"
"  vec2 f = v_uv*vec2(1280.0,800.0);\n"
"  vec2 w = f - fww_win.xy;\n"
"  vec3 p;\n"
"  if(w.x >= 0.0 && w.y >= 0.0 && w.x < 892.0 && w.y < 444.0){\n"
"    float dk = step(fww_win.w, w.y);\n"
"    vec4 D = mix(fww_d0, fww_d1, dk);\n"
"    float row0 = mix(fww_row.x, fww_row.y, dk);\n"
"    float yd = w.y - dk*fww_win.w;\n"                 /* 0..222 inside this deck's band */
"    float d = abs(yd - 111.0);\n"
"    float rr = floor(min(yd, 222.0-yd));\n"           /* row counted from the nearer edge */
"    int fy = int(f.y);\n"
"    float half_w = 0.4*step(0.5,fww_opt.x);\n"
"    float fbaa = step(0.5,fww_opt.x)*step(fww_opt.x,1.5);\n"
/* 1. the firmware's picture over this panel pixel's footprint: how much of it is key, and the
 *    (premultiplied) colour of whatever is not */
/* ZOOM 5: the firmware drew its marks for its own zoom; show them at twice their distance from the
 * playhead (sample at half the distance). The few pixels at the playhead itself are left alone. */
"    float ovs = mix(fww_ov.x, fww_ov.y, dk);\n"
"    float wxo = (abs(w.x - fww_win.z) < 2.5) ? w.x : fww_win.z + (w.x - fww_win.z)*ovs;\n"
"    float xl = max(wxo-half_w*fbaa, 0.0), xr = min(wxo+half_w*fbaa, 891.999);\n"
"    float x0 = floor(xl);\n"
"    float w1 = (fbaa > 0.5) ? clamp((xr-(x0+1.0))/max(xr-xl,0.0001),0.0,1.0) : 0.0;\n"
"    vec3 t0 = texelFetch(tex, ivec2(int(fww_win.x+x0), fy), 0).bgr;\n"
"    float k0 = iskey(t0);\n"
"    float kf = k0*(1.0-w1);\n"
"    vec3 ov = t0*(1.0-k0)*(1.0-w1);\n"
"    if(w1 > 0.004){\n"
"      vec3 t1 = texelFetch(tex, ivec2(int(fww_win.x+x0)+1, fy), 0).bgr;\n"
"      float k1 = iskey(t1);\n"
"      kf += k1*w1; ov += t1*(1.0-k1)*w1;\n"
"    }\n"
/* 2. what we draw, over the same footprint but in WAVE space, which slides under the window by a
 *    fraction of a pixel each frame (D.x is not an integer): that is the smooth scroll */
"    p = ov;\n"
"    if(kf > 0.004){\n"
"      float xw = w.x + D.x - fww_win.z;\n"
"      float l = xw-half_w, r = xw+half_w;\n"
"      float i0 = floor(l);\n"
"      float u1 = (half_w > 0.0) ? clamp((r-(i0+1.0))/max(r-l,0.0001),0.0,1.0) : 0.0;\n"
"      vec3 c = vec3(0.0);\n"
/* The band is at most 88 rows either side of the centre and the ticks live in the rows beyond it,
 * so a pixel needs the wave texture OR the tick texture, never both: each skips the other's
 * fetches (the rows beyond the band are a fifth of the window and are almost all empty). */
"      if(d <= 88.5){\n"
/* Zoomed out (two or more columns a pixel) neighbouring pixels differ wildly -- every peak is a
 * one-pixel spike -- and interpolating HEIGHTS makes each spike sink and rise again as it crosses
 * a panel pixel: its bright tip blinks, slowly enough to see because the wave scrolls slowly at
 * these zooms. There the two columns are shaded separately and mixed by coverage IN LINEAR LIGHT
 * (gamma 2: square, mix, root), so a spike gives off the same light wherever it sits between two
 * panel pixels. Mixing the encoded values does not: two pixels at half value are less than half
 * as bright as one at full. Zoomed in (one column a pixel) the height interpolation stays. */
"        float cmm = mix(fww_cm.x, fww_cm.y, dk);\n"
"#if FWW_LIN\n"
"        vec4 ca = colsample(i0, D, row0);\n"
"        vec4 cb = (u1 > 0.004) ? colsample(i0+1.0, D, row0) : ca;\n"
"        vec3 sa = shade1(ca, d, dk*8.0, cmm);\n"
"        c = sa;\n"
"        if(u1 > 0.004){ vec3 sb = shade1(cb, d, dk*8.0, cmm); c = sqrt(mix(sa*sa, sb*sb, u1)); }\n"
"#else\n"
/* Program 0. Magnified (ZOOM 5, under one column a pixel): the two columns either side of this
 * pixel's place on the column axis, heights interpolated between their centres -- a smooth outline
 * instead of two-pixel steps. Otherwise the two neighbouring wave pixels, as it always did. The
 * column numbers are chosen first so there are two fetches either way. */
"        float mag = step(D.y, 0.99);\n"
"        float tc = D.y*xw - 0.5;\n"
"        float ia = (mag > 0.5) ? floor(tc) : floor(D.y*i0 + 0.5);\n"
"        float ib = (mag > 0.5) ? floor(tc) + 1.0 : floor(D.y*(i0+1.0) + 0.5);\n"
"        float uu = (mag > 0.5) ? fract(tc) : u1;\n"
"        vec4 ca = colat(ia, D, row0), cb = colat(ib, D, row0);\n"
"        c = shadewave(ca, cb, uu, d, dk*8.0, cmm);\n"
"#endif\n"
"      } else if(fww_opt.y > 0.5 && rr >= 5.0 && rr < 23.0){\n"
"        vec2 T = mix(fww_tk.xz, fww_tk.yw, dk);\n"
"        vec4 ta = tick(i0, rr, D, T);\n"
"        vec4 tb = (u1 > 0.004) ? tick(i0+1.0, rr, D, T) : ta;\n"
"        c = mix(ta, tb, u1).rgb;\n"                           /* premultiplied: coverage-weighted */
"#if FWW_LIN\n"
"        c = sqrt(mix(ta.rgb*ta.rgb, tb.rgb*tb.rgb, u1));\n"
"#endif\n"   /* same light at every sub-pixel position */
"      }\n"
"      p += kf*c;\n"
"    }\n"
"  } else {\n"
"    p = texture(tex,v_uv).bgr;\n"
"  }\n"
"  frag = vec4(p,1.0);\n"
"}\n";

/* the FWW_LIN=1 variant of FS_FBW (malloc'd, never freed) */
static char *fww_variant_lin(void){
    static const char ver[]="#version 300 es\n";
    size_t n=strlen(FS_FBW)+64; char *b=malloc(n);
    snprintf(b,n,"%s#define FWW_LIN 1\n%s",ver,FS_FBW+sizeof ver-1);
    return b;
}
/* which program a frame needs. The linear-light one at EVERY zoom since 2026-12-05: it was first
 * kept for the zoomed-out steps only (the closest zoom had been judged perfect), but the closest
 * zoom has the same fault -- measured off-screen, a one-column peak's light swings 28 % as it
 * slides across a panel pixel with heights interpolated, 1 % with the columns mixed in linear
 * light; beat ticks 6.7 % against 0.7 %. RX3_FWW_LIN=0 still selects the old program. */
static int fww_want_lin(const struct fww *w){
    for(int d=0;d<2;d++) if(w->d[d].ready && w->d[d].zoom_raw<100) return 0;   /* ZOOM 5: the interpolating program */
    return w->d[0].ready || w->d[1].ready;
}

#endif /* FW_WAVE_H */
