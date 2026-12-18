/* cueline_overlay.h -- Cueline STACKED 3-band waveform overlay for the RX3 presenter.
 *
 * Replaces the firmware's (flickering, Pioneer-blue) expanded-waveform region with OUR tear-free
 * Cueline look, fed by live firmware data+position published to /dev/shm by rx3-wave-reader.py.
 *
 * This is a 1:1 C port of deck_view.py `_expanded_sharp` (the stacked concentric 3-band render):
 *   azul  CUE_LOW  #0057EA  = full envelope (outer border, height = peak)
 *   naranja CUE_MID2 #FE9B28 = share of (mid+high) spectral energy (middle ring)
 *   crema CUE_HIGH  #F7EBD5  = share of high energy (central core)
 * Bands are NESTED (concentric), realzadas con ^1.3 so the dominant band wins. Height = real peak.
 *
 * SHM layout (written by rx3-wave-reader.py, double-read via seq for tear-free):
 *   struct cue_wave_hdr {
 *     uint32_t magic;      // 'RXW1' = 0x31575852
 *     uint32_t seq;        // bumped before+after each write; reader retries if odd/mismatch
 *     float    pos_ms;     // current playhead position (ms)
 *     float    dur_ms;     // track length (ms)
 *     float    win_ms;     // expanded-view window width (ms) -- e.g. 8 beats
 *     uint32_t ncols;      // number of 3-band points that follow
 *     uint32_t deck;       // which deck (0..) this frame describes
 *     uint32_t _pad;
 *   } hdr;                 // 32 bytes
 *   uint8_t cols[ncols][4];// lo, mid, hi, pk  (0..255 each)
 *
 * The overlay is a strict no-op when the shm is absent, stale, or empty -> safe to ship: if the
 * reader isn't running the presenter shows exactly the firmware image as before.
 *
 * Integration into g2d-present.c (the non-plain path), after the fb0 scale-copy into frame[]:
 *     #include "cueline_overlay.h"
 *     static struct cue_ov OV; cue_overlay_init(&OV);   // once, before the loop
 *     ...
 *     // inside the loop, after the center scale-copy (the `for(y<1000) ... fr[x]=sr[xmap[x]]` block):
 *     cue_overlay_draw(&OV, frame, 1920, 1200);
 *
 * The waveform region (where the firmware draws the expanded wave, in CANVAS coords) is taken from
 * env RX3_WAVE_RECT="x,y,w,h" (canvas pixels), defaulting to the RX3 expanded-wave band. Find the
 * real rect once with a track loaded (see rx3-wave-cal.py / the finish procedure).
 */
#ifndef CUELINE_OVERLAY_H
#define CUELINE_OVERLAY_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <stdio.h>

#define CUE_WAVE_MAGIC 0x31575852u   /* 'RXW1' */
#ifndef CUE_WAVE_SHM
#define CUE_WAVE_SHM "/dev/shm/rx3-wave"
#endif
#define CUE_MAX_COLS 131072   /* >= any track's detail cols (150/s * ~870s); was 65536 (cut ~8min tracks) */

struct cue_wave_hdr {
	uint32_t magic, seq;
	float    pos_ms, dur_ms, win_ms;
	uint32_t ncols, deck, _pad;
};

/* Cueline palette (0x00RRGGBB, matches frame[] XRGB8888). From pioneer_palette.py. */
#define CUE_LOW_RGB  0x000057EAu   /* azul graves (envolvente / borde) */
#define CUE_MID2_RGB 0x00FE9B28u   /* naranja medios+agudos (anillo)   */
#define CUE_HIGH_RGB 0x00F7EBD5u   /* crema agudos (nucleo central)     */

struct cue_ov {
	int fd;
	size_t map_sz;
	volatile uint8_t *map;   /* mmapped shm, or NULL */
	int rx, ry, rw, rh;      /* waveform region in canvas coords */
	uint32_t bg;             /* region background (firmware wave is cleared to this) */
	int mode;                /* 0=3band (stacked concentric), 1=rgb (3color), 2=blue (mono+white core) */
	float phead;             /* playhead position as fraction of width (0.5=center; RX3 ~0.27, past left / future right) */
	uint32_t *scratch;       /* cached rw*rh scratch: draw here (fast strided) then copy row-wise to canvas */
	struct cue_wave_hdr last_h; int have_last;  /* last good frame: redraw it if a snapshot tears (no firmware flicker) */
	char path[256];          /* shm path to (lazily) open; empty = permanently disabled */
	uint8_t cols[CUE_MAX_COLS*4];  /* local tear-free snapshot */
	float *gmap;   /* /dev/shm/rx3-grid: period_ms, phase_ms */
};

/* (lazy) open+mmap o->path into o->map. no-op if already mapped or no path. */
static inline void cue_overlay_tryopen(struct cue_ov *o){
	if(o->map || !o->path[0]) return;
	int fd=open(o->path,O_RDONLY);
	if(fd<0) return;   /* reader hasn't created it yet -- retry next frame */
	void *m=mmap(0,o->map_sz,PROT_READ,MAP_SHARED,fd,0);
	if(m!=MAP_FAILED){o->fd=fd;o->map=(volatile uint8_t*)m;
		fprintf(stderr,"cueline: overlay armed, shm %s rect %d,%d,%d,%d\n",o->path,o->rx,o->ry,o->rw,o->rh);}
	else close(fd);
}

/* Origin of the firmware's fb0 rect inside our canvas. pi-controls.h owns the layout and is
 * included before this header, so these follow it; the fallbacks only matter if this header is
 * ever used on its own. Getting them wrong shifts the recolor's source sampling and the wave
 * comes out smeared, so they must never be hand-duplicated. */
#ifndef CUE_FB_X
# ifdef FB_X
#  define CUE_FB_X FB_X
# else
#  define CUE_FB_X 160
# endif
#endif
#ifndef CUE_FB_Y
# ifdef FB_Y
#  define CUE_FB_Y FB_Y
# else
#  define CUE_FB_Y 100
# endif
#endif
/* env name with optional suffix: cue_envname("RX3_WAVE_RECT","2") -> "RX3_WAVE_RECT2" */
static inline const char *cue_envname(const char *base,const char *sfx){
	static char buf[64]; snprintf(buf,sizeof(buf),"%s%s",base,sfx?sfx:""); return buf;
}
/* sfx="" for deck0 (RX3_WAVE_RECT/SHM), "2" for deck1 (RX3_WAVE_RECT2/SHM2), etc. */
static inline void cue_overlay_init(struct cue_ov *o,const char *sfx){
	memset(o,0,sizeof(*o));
	o->fd=-1; o->map=NULL;
	/* default region: RX3 expanded-wave band in canvas coords (1920x1200, firmware fb0 1280x800 ->
	 * scaled into the canvas fb rect at 5/4). Override with RX3_WAVE_RECT="x,y,w,h". */
	o->rx=CUE_FB_X; o->ry=CUE_FB_Y+250; o->rw=1600; o->rh=360;
	const char *r=getenv(cue_envname("RX3_WAVE_RECT",sfx));
	if(r){int a,b,c,d; if(sscanf(r,"%d,%d,%d,%d",&a,&b,&c,&d)==4){o->rx=a;o->ry=b;o->rw=c;o->rh=d;}}
	o->bg=0x00000000u; const char *bgs=getenv(cue_envname("RX3_WAVE_BG",sfx));
	if(bgs){o->bg=(uint32_t)strtoul(bgs,0,0)&0x00ffffffu;}
	o->mode=0; const char *wc=getenv("WAVE_COLOR");   /* 3band (default) | rgb/3color | blue */
	if(wc){ if(!strcmp(wc,"rgb")||!strcmp(wc,"3color"))o->mode=1; else if(!strcmp(wc,"blue"))o->mode=2; }
	o->phead=0.5f; const char *ph=getenv(cue_envname("RX3_WAVE_PHEAD",sfx));  /* playhead fraction of width */
	if(ph){ float f=atof(ph); if(f>0.f&&f<1.f) o->phead=f; }
	if(o->rw>=2&&o->rh>=2) o->scratch=(uint32_t*)malloc((size_t)o->rw*o->rh*4);
	const char *penv=getenv(cue_envname("RX3_WAVE_SHM",sfx));
	if(sfx && sfx[0] && !penv){ fprintf(stderr,"cueline[%s]: no RX3_WAVE_SHM%s -> deck disabled\n",sfx,sfx); return; }
	const char *p=penv?penv:CUE_WAVE_SHM;
	o->map_sz=sizeof(struct cue_wave_hdr)+(size_t)CUE_MAX_COLS*4;
	snprintf(o->path,sizeof(o->path),"%s",p);   /* stored -> lazily (re)opened from cue_overlay_draw */
	cue_overlay_tryopen(o);
	if(!o->map) fprintf(stderr,"cueline: shm %s not ready -> will retry each frame (firmware wave until then)\n",p);
}

/* tear-free read of the shm header+cols into the local snapshot. returns ncols (0 => nothing to draw). */
static inline uint32_t cue_overlay_snapshot(struct cue_ov *o, struct cue_wave_hdr *out){
	if(!o->map) return 0;
	volatile struct cue_wave_hdr *h=(volatile struct cue_wave_hdr*)o->map;
	for(int tries=0;tries<3;tries++){
		uint32_t s0=h->seq;
		if(h->magic!=CUE_WAVE_MAGIC){return 0;}
		struct cue_wave_hdr tmp;
		tmp.magic=h->magic; tmp.seq=s0; tmp.pos_ms=h->pos_ms; tmp.dur_ms=h->dur_ms;
		tmp.win_ms=h->win_ms; tmp.ncols=h->ncols; tmp.deck=h->deck;
		uint32_t n=tmp.ncols; if(n==0||n>CUE_MAX_COLS) return 0;
		memcpy(o->cols, (const void*)(o->map+sizeof(struct cue_wave_hdr)), (size_t)n*4);
		uint32_t s1=h->seq;
		if(s0==s1 && !(s0&1)){ *out=tmp; return n; }   /* stable, even seq => consistent */
	}
	return 0;
}

/* Render the Cueline stacked wave into frame[] (canvas_w x canvas_h, XRGB8888), replacing the
 * waveform region. Clips to canvas. No-op if shm empty/stale. */
static inline void cue_overlay_draw(struct cue_ov *o, uint32_t *frame, int canvas_w, int canvas_h){
	if(getenv("RX3_WAVE_TEST")){  /* calibration: fill whole rect magenta so the scanout dump shows where it lands */
		int x0=o->rx,y0=o->ry,W=o->rw,H=o->rh;
		for(int py=y0;py<y0+H;py++)for(int px=x0;px<x0+W;px++)
			if(px>=0&&px<canvas_w&&py>=0&&py<canvas_h) frame[py*canvas_w+px]=0x00FF00FFu;
		return;
	}
	cue_overlay_tryopen(o);   /* lazy: pick up the shm once the reader creates it */
	struct cue_wave_hdr h;
	uint32_t nd=cue_overlay_snapshot(o,&h);
	if(nd && h.dur_ms>0.f && h.win_ms>0.f){ o->last_h=h; o->have_last=1; }  /* cache last good */
	else if(o->have_last){ h=o->last_h; }   /* snapshot torn -> redraw last good (cols stable) = no flicker */
	else return;                            /* never had data -> firmware wave (startup only) */
	nd=h.ncols; if(nd>CUE_MAX_COLS) nd=CUE_MAX_COLS; if(!nd) return;
	int x0=o->rx, y0=o->ry, W=o->rw, H=o->rh;
	if(W<2||H<2||!o->scratch) return;
	uint32_t *sc=o->scratch;             /* draw into the CACHED scratch (strided writes fast), copy row-wise after */
	int ymid=H/2;
	float half=H*0.46f;
	float t0=h.pos_ms - h.win_ms*o->phead;   /* window left edge: playhead at fraction o->phead of the width */
	const uint8_t *C=o->cols;
	if(o->bg==0u) memset(sc,0,(size_t)W*H*4);
	else for(int i=0;i<W*H;i++) sc[i]=o->bg;
	for(int px=0; px<W; px++){
		float ms=t0 + ((float)px+0.5f)/W*h.win_ms;
		if(ms<0.f || ms>h.dur_ms) continue;           /* outside track -> stays bg (black) */
		float fi=ms/h.dur_ms*nd; if(fi<0)fi=0; if(fi>nd-1-1e-3f)fi=nd-1-1e-3f;
		int i0=(int)fi; float fr=fi-i0; int i1=i0+1; if((uint32_t)i1>=nd)i1=nd-1;
		float lo=((1-fr)*C[i0*4+0]+fr*C[i1*4+0])/255.f;
		float mid=((1-fr)*C[i0*4+1]+fr*C[i1*4+1])/255.f;
		float hi=((1-fr)*C[i0*4+2]+fr*C[i1*4+2])/255.f;
		float pk=((1-fr)*C[i0*4+3]+fr*C[i1*4+3])/255.f;
		float l2=powf(lo,1.3f), m2=powf(mid,1.3f), h2=powf(hi,1.3f);
		float tot=l2+m2+h2+1e-6f;
		float env=(pk<0?0:pk>1?1:pk)*half;
		int ihl=(int)(env+0.5f); if(ihl>ymid) ihl=ymid;
		if(o->mode==1){            /* rgb / 3color: solid additive color per column (R=hi,G=mid,B=lo) to env */
			int rr=(int)(hi*255+.5f),gg=(int)(mid*255+.5f),bb=(int)(lo*255+.5f);
			if(rr>255)rr=255; if(gg>255)gg=255; if(bb>255)bb=255;
			uint32_t col=((uint32_t)rr<<16)|((uint32_t)gg<<8)|(uint32_t)bb;
			for(int d=0; d<=ihl; d++){ sc[(ymid-d)*W+px]=col; int yl=ymid+d; if(d&&yl<H) sc[yl*W+px]=col; }
		} else if(o->mode==2){     /* blue mono + white core by high share */
			int ihw=(int)(env*h2/tot+.5f);
			for(int d=0; d<=ihl; d++){ uint32_t col=(d<=ihw)?0x00EBF5FFu:CUE_LOW_RGB; sc[(ymid-d)*W+px]=col; int yl=ymid+d; if(d&&yl<H) sc[yl*W+px]=col; }
		} else {                   /* 3band stacked concentric (default) */
			int ihm=(int)(env*(m2+h2)/tot+.5f), ihh=(int)(env*h2/tot+.5f);
			for(int d=0; d<=ihl; d++){ uint32_t col=d<=ihh?CUE_HIGH_RGB:d<=ihm?CUE_MID2_RGB:CUE_LOW_RGB; sc[(ymid-d)*W+px]=col; int yl=ymid+d; if(d&&yl<H) sc[yl*W+px]=col; }
		}
	}
	/* our own beat grid, synced to our position (the firmware's ticks update at its own ~29fps and
	 * flashed over our 57fps wave). period/phase come from the ANLZ beatgrid via /dev/shm/rx3-grid. */
	if(o->gmap && o->gmap[0]<=1.f){ munmap(o->gmap,8); o->gmap=NULL; }  /* reader recreated the file */
	if(!o->gmap){
		int gf=open("/dev/shm/rx3-grid",O_RDONLY);
		if(gf>=0){ o->gmap=(float*)mmap(0,8,PROT_READ,MAP_SHARED,gf,0); if(o->gmap==MAP_FAILED)o->gmap=NULL; close(gf); }
	}
	if(o->gmap && o->gmap[0]>1.f){
		float per=o->gmap[0], ph=o->gmap[1];
		float k0=floorf((t0-ph)/per), k1=ceilf((t0+h.win_ms-ph)/per);
		for(float k=k0;k<=k1;k++){
			float bt=ph+k*per;
			int gx=(int)((bt-t0)/h.win_ms*W+0.5f);
			if(gx<0||gx>=W)continue;
			int bar=((int)k%4)==0;
			uint32_t gc=bar?0x00FF2828u:0x00CCCCCCu;   /* match approved look: grey beats, red bars */
			for(int yy=0;yy<H;yy++) sc[yy*W+gx]=gc;
		}
	}
	/* playhead: red vertical line at the phead fraction (Cueline #FF2828) */
	int phx=(int)(o->phead*W+0.5f);
	if(phx>=0&&phx<W) for(int yy=0;yy<H;yy++) sc[yy*W+phx]=0x00FFFFFFu;   /* firmware playhead is white */
	/* cover the firmware's grid ticks just outside the rect (they update at ~29fps and flash) */
	for(int yy=y0-14; yy<y0+H+14; yy++){
		if(yy>=y0&&yy<y0+H)continue;
		if(yy<0||yy>=canvas_h)continue;
		for(int px=x0;px<x0+W&&px<canvas_w;px++) if(px>=0) frame[(size_t)yy*canvas_w+px]=o->bg;
	}
	/* copy scratch -> canvas region ROW-WISE (sequential write-combine = fast) */
	int dx0=(x0<0)?-x0:0, dx1=(x0+W>canvas_w)?(canvas_w-x0):W;
	for(int yy=0; yy<H; yy++){ int cy=y0+yy; if(cy<0||cy>=canvas_h) continue;
		if(dx1>dx0) memcpy(frame+(size_t)cy*canvas_w+x0+dx0, sc+(size_t)yy*W+dx0, (size_t)(dx1-dx0)*4);
	}
}

/* ---- RECOLOR mode: Cueline stacked 3-band, synthesised from the firmware's wave, PRESERVING its detail ----
 * The firmware renders the expanded wave as a filled BLUE shape (brightness = anti-aliased edge) plus its beat
 * grid, cue/beat markers and white playhead line. We recolour ONLY the blue wave pixels, in place: each gets a
 * Cueline band from its vertical distance to the column's envelope -- cream core (agudos) / orange body (medios) /
 * thin blue rim (graves) -- so it reads as the orange-dominant Cueline stack. Every non-blue pixel (grid, markers,
 * playhead, background) passes through untouched, so all firmware DETAIL and the full right/future edge survive.
 * `frame` already holds the firmware wave scaled into canvas coords (the centre scale-copy ran first); `s` unused. */
static inline int cue_overlay_recolor(struct cue_ov *o, const uint32_t *s, uint32_t *frame, int canvas_w, int canvas_h){
	int x0=o->rx, y0=o->ry, W=o->rw, H=o->rh;
	if(W<2||H<2||W>2560) return -1;
	int x1=x0+W, y1=y0+H;
	if(x0<0)x0=0; if(y0<0)y0=0; if(x1>canvas_w)x1=canvas_w; if(y1>canvas_h)y1=canvas_h;
	if(x1<=x0||y1<=y0) return -1;
	/* Firmware runs in NATIVE 3BAND mode (WaveFormColor=4, poked in memory at boot): it draws the REAL
	 * frequency 3-band -- blue bass, orange mids, white highs (Pioneer palette). We only REMAP those three
	 * native colours to the exact Cueline palette and PASS EVERYTHING ELSE THROUGH (playhead, beat grid,
	 * red markers, background are already scale-copied into `frame` before this call).
	 *   native blue  r~0  g~80  b~224  -> CUE_LOW_RGB  (#0057EA graves)
	 *   native orange r176-240 g96-160 b~0 -> CUE_MID2_RGB (#FE9B28 medios)
	 *   native white r240 g240 b240  -> CUE_HIGH_RGB (#F7EBD5 crema agudos)
	 * Read the wave from `s` (fb0, cached -> fast); write `frame` (canvas). fb0 is 1280x800, canvas maps
	 * x=(px-CUE_FB_X)*4/5, y=(py-CUE_FB_Y)*4/5. This is a cheap single-pass remap (no envelope/vertical scan). */
	#define CUE_ISBLUE(r,g,b)   ((b)>140 && (b)>(r)+60)
	#define CUE_ISORANGE(r,g,b) ((r)>140 && (g)>50 && (r)>(b)+60 && (b)<120)
	#define CUE_ISWHITE(r,g,b)  ((r)>190 && (g)>190 && (b)>170)
	/* GATE: orange is a wave-only colour (UI chrome has ~none). Quarter-sample a count first; skip the whole
	 * remap on SOURCE/BROWSE/menus so their white text isn't tinted to cream. */
	long orange=0;
	for(int py=y0; py<y1; py+=2){
		int fy=((py-CUE_FB_Y)*4)/5; if(fy<0||fy>=800) continue;
		const uint32_t *srow=s+(size_t)fy*1280;
		for(int px=x0; px<x1; px+=2){
			int fx=((px-CUE_FB_X)*4)/5; if(fx<0||fx>=1280) continue;
			uint32_t p=srow[fx]; int r=(p>>16)&0xff,g=(p>>8)&0xff,b=p&0xff;
			if(CUE_ISORANGE(r,g,b) && ++orange>=40) goto cue_do_remap;
		}
	}
	return 0;                                        /* gate said "not a wave" -> canvas untouched */
	cue_do_remap:
	for(int py=y0; py<y1; py++){
		uint32_t *row=frame+(size_t)py*canvas_w;
		int fy=((py-CUE_FB_Y)*4)/5; if(fy<0||fy>=800) continue;
		const uint32_t *srow=s+(size_t)fy*1280;
		for(int px=x0; px<x1; px++){
			int fx=((px-CUE_FB_X)*4)/5; if(fx<0||fx>=1280) continue;
			uint32_t p=srow[fx]; int r=(p>>16)&0xff,g=(p>>8)&0xff,b=p&0xff;
			if(CUE_ISWHITE(r,g,b))       row[px]=CUE_HIGH_RGB;
			else if(CUE_ISBLUE(r,g,b))   row[px]=CUE_LOW_RGB;
			else if(CUE_ISORANGE(r,g,b)) row[px]=CUE_MID2_RGB;
			/* else: leave the scale-copied firmware pixel (playhead/grid/markers preserved) */
		}
	}
	#undef CUE_ISBLUE
	#undef CUE_ISORANGE
	#undef CUE_ISWHITE
	return 1;
}

#endif /* CUELINE_OVERLAY_H */
