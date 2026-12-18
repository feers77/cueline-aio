/* gpu-present.c -- the compositor, on the PowerVR instead of the CPU.
 *
 * Same output as fb-present-atomic-wave.c, same chrome, same Cueline palette. The difference is
 * who does the work. The CPU path scales the player's 1280x800 framebuffer into a 1600x1000 window
 * of a 1920x1200 canvas, walks every pixel of the waveform band remapping three colours, then asks
 * the sunxi G2D to rotate the canvas 90 degrees into the panel's 1200x1920 -- 8.5 ms of CPU per
 * frame. Here the scale is a texture lookup, the rotation is four vertex positions, and the recolor
 * is six compares in a fragment shader: 0.03 ms of CPU, measured.
 *
 * This is not about frame rate. The CPU path already presents at the panel's exact refresh with no
 * dropped frames. It is about giving the CPU back for the deck work ahead.
 *
 * Why it is a separate binary rather than a flag inside the old one: the CPU path works, and it
 * stays the fallback. The watchdog runs one or the other, and if this ever fails to come up the
 * recovery is to launch the old one -- no reboot. The chrome is NOT duplicated: both include
 * chrome_render.h, because two copies of the button rendering would drift and a button that lies
 * about what is switched on is worse than no button.
 *
 * Measured on the hardware, per frame of CPU:
 *   CPU path (today)                        8.5  ms
 *   this, with glTexSubImage2D upload       ~4.6 ms
 *   this, once fbshim hands us a dmabuf     ~0.8 ms   (next step; the upload is what is left)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <gbm.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include "pi-controls.h"
#define WIFI_DRAW
#define TUT_DRAW
#include "chrome_render.h"
#include "own_deck.h"
#include "cueline_overlay.h"
#include "fw_wave.h"

#define SRCW 1280
#define SRCH 800

static volatile sig_atomic_t g_quit=0;
static void onterm(int s){(void)s;g_quit=1;}
/* g_dump / ondump come from chrome_render.h. SIGUSR1 writes the frame we actually produced to
 * /tmp/gpu-present.ppm: reading back what the GPU really rendered is the only way to tell a
 * geometry bug from a colour bug from outside, and guessing from a photo of the panel wasted a
 * round. Same signal and same meaning as the CPU presenter, so the two dumps are comparable. */

static long long usnow(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (long long)t.tv_sec*1000000+t.tv_nsec/1000;}
static double cpu_ms(void){struct rusage u;getrusage(RUSAGE_SELF,&u);
    return (u.ru_utime.tv_sec+u.ru_stime.tv_sec)*1000.0+(u.ru_utime.tv_usec+u.ru_stime.tv_usec)/1000.0;}

/* ---------------------------------------------------------------- shaders */
static const char *VS =
"#version 300 es\n"
"layout(location=0) in vec2 pos;\n"
"layout(location=1) in vec2 uv;\n"
"out vec2 v_uv;\n"
"void main(){ v_uv=uv; gl_Position=vec4(pos,0.0,1.0); }\n";

/* Plain blit, for the chrome texture. */
static const char *FS_PLAIN =
"#version 300 es\n"
"precision mediump float;\n"
"uniform sampler2D tex;\n"
"in vec2 v_uv;\n"
"out vec4 frag;\n"
"void main(){ frag=vec4(texture(tex,v_uv).bgr,1.0); }\n";

/* Straight copy, no channel swap: for a texture we rendered ourselves (the wave window's FBO). */
static const char *FS_COPY =
"#version 300 es\n"
"precision mediump float;\n"
"uniform sampler2D tex;\n"
"in vec2 v_uv;\n"
"out vec4 frag;\n"
"void main(){ frag=vec4(texture(tex,v_uv).rgb,1.0); }\n";

/* The player's framebuffer, with the Cueline recolor applied only inside the waveform rects.
 *
 * CONTINUOUS, NOT CLASSIFIED. The obvious implementation tests thresholds and snaps each pixel to
 * one of three palette entries. That is what the CPU path does, and it blinks: measured on the
 * hardware, 40% of the lit pixels in the waveform change class between two frames 35 ms apart, and
 * 27% of them sit within 15 levels of a threshold. A pixel on a boundary flips between a Cueline
 * colour and the player\'s own as the wave scrolls by a fraction of a pixel. It is invisible when
 * zoomed in, where the wave is thick and saturated, and obvious zoomed out, where the wave is
 * almost entirely thin antialiased edges -- which is exactly what the symptom looked like.
 *
 * So instead of picking a colour, blend them: how blue, how orange and how achromatic a pixel is
 * become weights, and the output is the corresponding mix of the Cueline palette, faded in by
 * brightness. A pixel halfway between two bands now gets a colour halfway between them instead of
 * jumping, so there is nothing left to flip. It also removes the branches entirely, which sidesteps
 * the driver miscompile described below.
 *
 * Two guards keep the non-waveform content intact, the same things the threshold version protected:
 * orange needs real green in it, so the red cue markers (g=0) fall through untouched; and
 * achromatic only counts when bright, so the dim grey beat grid is not tinted cream.
 *
 * THE BRANCHING VERSION, FOR THE RECORD -- written deliberately without an else-if chain. That form --
 *     if(white) p=HIGH; else if(blue) p=LOW; else if(orange) p=MID2;
 * -- is miscompiled by this PowerVR driver: it took the orange branch for pixels whose r,g,b were
 * all zero, turning the waveform's black background solid orange. That was confirmed, not guessed:
 * a debug build that false-coloured each branch showed the orange branch firing everywhere, and a
 * second one that echoed r,g,b back out printed (0,0,0) for the very same pixels. Separate ifs in
 * reverse priority order (lowest first, so the highest-priority match wins by overwriting) produce
 * the same result and compile correctly. highp for the same reason -- do not "simplify" this back.
 * The rects arrive in CANVAS coordinates, the same ones RX3_WAVE_RECT uses, so there is one
 * definition of where the waveform is and the CPU path and this agree by construction. */
static const char *FS_FB =
"#version 300 es\n"
"precision highp float;\n"
"uniform sampler2D tex;\n"
"uniform vec4 rect1;\n"           /* canvas-space x,y,w,h; w<=0 disables */
"uniform vec4 rect2;\n"
"uniform vec2 fborg;\n"           /* FB_X, FB_Y   */
"uniform vec2 fbsize;\n"          /* FB_W, FB_H   */
"in vec2 v_uv;\n"
"out vec4 frag;\n"
"const vec3 CUE_LOW  = vec3(0.0,0.341,0.918);\n"    /* #0057EA bass  */
"const vec3 CUE_MID2 = vec3(0.996,0.608,0.157);\n"  /* #FE9B28 mids  */
"const vec3 CUE_HIGH = vec3(0.969,0.922,0.835);\n"  /* #F7EBD5 highs */
"bool inrect(vec2 c, vec4 r){ return r.z>0.0 && c.x>=r.x && c.x<r.x+r.z && c.y>=r.y && c.y<r.y+r.w; }\n"
/* Which rect this pixel is in, branchless -- the driver miscompile note below is about chains of
 * else-if, and a chain here would decide the same thing twice. */
"vec4 whichrect(vec2 c){\n"
"  float a = (inrect(c,rect1) ? 1.0 : 0.0);\n"
"  float b = (inrect(c,rect2) ? 1.0 : 0.0);\n"
"  return rect1*a + rect2*b*(1.0-a);\n"
"}\n"
"void main(){\n"
"  vec3 p = texture(tex,v_uv).bgr;\n"                /* the fb is BGRA */
"  vec2 canvas = fborg + v_uv*fbsize;\n"
"  vec4 R = whichrect(canvas);\n"
"  if(R.z > 0.0){\n"
"    float r=p.r*255.0, g=p.g*255.0, b=p.b*255.0;\n"
"    float mx = max(r,max(g,b));\n"
"    float mn = min(r,min(g,b));\n"
"    float d  = max(mx,1.0);\n"
"    float nr = r/d, ng = g/d, nb = b/d;\n"
"    float wW = (mn/d) * smoothstep(120.0,190.0,mx);\n"   /* achromatic = highs */
"    float chroma = 1.0 - mn/d;\n"
"    float wB = clamp(nb-nr,0.0,1.0) * chroma;\n"         /* blue  = bass  */
"    float wO = clamp(nr-nb,0.0,1.0) * chroma * smoothstep(0.15,0.35,ng);\n" /* orange = mids */
"    float tot = wB+wO+wW;\n"
"    if(tot > 0.05){\n"
"      vec3 cue = (wB*CUE_LOW + wO*CUE_MID2 + wW*CUE_HIGH)/tot;\n"
"      p = mix(p, cue, smoothstep(8.0,72.0,mx));\n"
"    }\n"
/* The beat grid. The firmware draws one-pixel anti-aliased lines at every beat, across the full
 * height of the band, and the player's 1280x800 is stretched 1.25x to the canvas -- so a hairline
 * either survives (nearest) or is averaged into its neighbours (linear) and disappears. Measured on
 * the board: 41 bright line columns in the player's framebuffer, 0 on the panel.
 *
 * The grid is restored rather than re-synthesised because the firmware knows where the beats are
 * and we do not: the presenter gets no BPM and no beat phase, and inventing them would put the lines
 * in the wrong place on any track whose grid is offset.
 *
 * The test is geometry, not colour: an achromatic pixel FAR FROM THE CENTRE LINE can only be a grid
 * line or the playhead, because the wave's own high band sits at the centre. Without the distance
 * term every cream core pixel would be blown out.
 *
 * SHIMMER FIX (user report: the white lines flash, worse zoomed out): a hard threshold on one
 * nearest-sampled texel turns the grid on and off as the wave scrolls sub-pixel, because the sampled
 * texel alternates between the line's bright core, its anti-aliased edge and the background. So the
 * weight is averaged over a 2x2 tap neighbourhood (smooth in the scroll) and the target is a light
 * grey, not pure white -- less contrast to flash with, and closer to the firmware's own grid. */
"    float half_h = R.w*0.5;\n"
"    float dist = abs(canvas.y-(R.y+half_h))/half_h;\n"
"    vec2 ts = 1.0/fbsize;\n"
"    float gw = 0.0;\n"
"    for(int i=0;i<4;i++){\n"
"      vec2 o = vec2(float(i&1)*0.5, float(i>>1)*0.5)*ts;\n"
"      vec3 t = texture(tex, v_uv+o).bgr*255.0;\n"
"      float tmx = max(t.r,max(t.g,t.b));\n"
"      float tmn = min(t.r,min(t.g,t.b));\n"
"      gw += (1.0-smoothstep(12.0,40.0,tmx-tmn)) * smoothstep(90.0,190.0,tmx);\n"
"    }\n"
"    gw *= 0.25 * smoothstep(0.25,0.45,dist);\n"
"    p = mix(p, vec3(0.80,0.80,0.80), gw);\n"
"  }\n"
"  frag = vec4(p,1.0);\n"
"}\n";

/* RX3_GPU_DEBUG=1: false-colour which recolor rule fires where. A black source pixel was coming
 * out as CUE_MID2, which the rule chain cannot do, so the next step is to stop reasoning about the
 * chain and have it tell us which branch it actually takes.
 *   green   = matched WHITE     cyan    = matched BLUE
 *   magenta = matched ORANGE    red     = inside the rect, matched nothing
 * Anything outside the rects passes through untouched. */

/* HW own-wave: sample the rekordbox cache cols texture at our 57fps position; grid from ANLZ
 * period/phase; zero CPU per frame beyond the pos uniform. The CPU overlay path made the fw
 * stick/bounce (user: "tiene que ser con HW"), so the wave lives in the shader. */
static const char *FS_WAVE =
"#version 300 es\n"
"precision highp float;\n"
"in vec2 v_uv;\n"
"out vec4 frag;\n"
"uniform sampler2D cols;\n"
"uniform vec4 wpos;\n"
"uniform vec4 wgrid;\n"
"uniform vec4 wsize;\n"
"void main(){\n"
"  float pos=wpos.x, dur=wpos.y, win=wpos.z, nc=wpos.w;\n"
"  float per=wgrid.x, ph=wgrid.y, phead=wgrid.z, W=wgrid.w;\n"
"  float tw=wsize.x, rows=wsize.y;\n"
"  float t0=pos-win*phead;\n"
"  float ms=t0+v_uv.x*win;\n"
"  vec3 p=vec3(0.0);\n"
"  if(ms>=0.0&&ms<=dur&&nc>1.0){\n"
"    float fi=ms/dur*nc; fi=clamp(fi,0.0,nc-1.001);\n"
"    float cx=mod(fi,tw), cy=floor(fi/tw);\n"
"    vec4 c=texture(cols, vec2((cx+0.5)/tw,(cy+0.5)/rows));\n"
"    float lo=c.r, mid=c.g, hi=c.b, pk=c.a;\n"
"    float l2=pow(lo,1.3), m2=pow(mid,1.3), h2=pow(hi,1.3);\n"
"    float tot=l2+m2+h2+1e-6;\n"
"    float d=abs(v_uv.y-0.5)*2.0;\n"
"    float env=clamp(pk,0.0,1.0)*0.92;\n"
"    float ihh=env*h2/tot, ihm=env*(m2+h2)/tot;\n"
"    if(d<=env){\n"
"      if(d<=ihh) p=vec3(0.969,0.922,0.835);\n"
"      else if(d<=ihm) p=vec3(0.996,0.608,0.157);\n"
"      else p=vec3(0.0,0.341,0.918);\n"
"    }\n"
"  }\n"
"  if(per>1.0){\n"
"    float k=floor((ms-ph)/per+0.5);\n"
"    float bt=ph+k*per;\n"
"    float gx=(bt-t0)/win;\n"
"    if(abs(v_uv.x-gx)<0.5/W){\n"
"      p = (mod(k,4.0)==0.0)? vec3(1.0,0.157,0.157) : vec3(0.8);\n"
"    }\n"
"  }\n"
"  if(abs(v_uv.x-phead)<0.5/W) p=vec3(1.0);\n"
"  frag=vec4(p,1.0);\n"
"}\n";

/* own full-deck render texture: stored RGB, no BGRA swap */
static const char *FS_OWN =
"#version 300 es\n"
"precision mediump float;\n"
"uniform sampler2D tex;\n"
"in vec2 v_uv;\n"
"out vec4 frag;\n"
"void main(){ frag=vec4(texture(tex,v_uv).rgb,1.0); }\n";
static const char *FS_DBG =
"#version 300 es\n"
"precision highp float;\n"
"uniform sampler2D tex;\n"
"uniform vec4 rect1;\n"
"uniform vec4 rect2;\n"
"uniform vec2 fborg;\n"
"uniform vec2 fbsize;\n"
"in vec2 v_uv;\n"
"out vec4 frag;\n"
"bool inrect(vec2 c, vec4 r){ return r.z>0.0 && c.x>=r.x && c.x<r.x+r.z && c.y>=r.y && c.y<r.y+r.w; }\n"
"void main(){\n"
"  vec3 p = texture(tex,v_uv).bgr;\n"
"  vec2 canvas = fborg + v_uv*fbsize;\n"
"  if(inrect(canvas,rect1) || inrect(canvas,rect2)){\n"
"    float r=p.r*255.0, g=p.g*255.0, b=p.b*255.0;\n"
"    p = vec3(r,g,b)/255.0;\n"   /* echo back exactly what the rules are being fed */
"  }\n"
"  frag = vec4(p,1.0);\n"
"}\n";

static GLuint mksh(GLenum t,const char*src,const char*what){
    GLuint s=glCreateShader(t); glShaderSource(s,1,&src,NULL); glCompileShader(s);
    GLint ok=0; glGetShaderiv(s,GL_COMPILE_STATUS,&ok);
    if(!ok){char l[2048];glGetShaderInfoLog(s,sizeof l,NULL,l);
        fprintf(stderr,"gpu-present: %s shader: %s\n",what,l);exit(1);}
    return s;
}
static GLuint mkprog(const char*fs,const char*what){
    GLuint p=glCreateProgram();
    glAttachShader(p,mksh(GL_VERTEX_SHADER,VS,what));
    glAttachShader(p,mksh(GL_FRAGMENT_SHADER,fs,what));
    glLinkProgram(p);
    GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if(!ok){char l[2048];glGetProgramInfoLog(p,sizeof l,NULL,l);
        fprintf(stderr,"gpu-present: %s link: %s\n",what,l);exit(1);}
    return p;
}
/* NEAREST, not LINEAR, for the player's framebuffer. The 1280x800 image is stretched 1.25x to the
 * canvas, and the beat grid is a ONE-pixel feature: with LINEAR each hairline is averaged with the
 * dark column beside it and the whole grid fades out (41 bright line columns in the player's
 * framebuffer, 0 on the panel -- measured, not inferred). The CPU presenter has always sampled
 * nearest, so this also makes the two paths look the same, which is the point of keeping the CPU one
 * as a fallback. RX3_FB_LINEAR=1 restores the smoother (grid-losing) filter for comparison. */
static int FB_NEAREST = 1;
static GLuint mktex(int w,int h){
    GLuint t; glGenTextures(1,&t); glBindTexture(GL_TEXTURE_2D,t);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
    GLint filt = FB_NEAREST?GL_NEAREST:GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,filt);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,filt);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    return t;
}

/* Keep one DRM fb per gbm_bo. The surface recycles a small set of buffers, so after the first few
 * frames drmModeAddFB2 is never called again. */
#define MAXBO 8
static struct { struct gbm_bo *bo; uint32_t fb; } bocache[MAXBO];
static uint32_t fb_for_bo(int fd,struct gbm_bo *bo,uint32_t w,uint32_t h){
    for(int i=0;i<MAXBO;i++) if(bocache[i].bo==bo) return bocache[i].fb;
    uint32_t handles[4]={gbm_bo_get_handle(bo).u32,0,0,0};
    uint32_t strides[4]={gbm_bo_get_stride(bo),0,0,0};
    uint32_t offs[4]={0,0,0,0}, fb=0;
    if(drmModeAddFB2(fd,w,h,GBM_FORMAT_XRGB8888,handles,strides,offs,&fb,0)){
        fprintf(stderr,"gpu-present: drmModeAddFB2: %s\n",strerror(errno)); return 0; }
    for(int i=0;i<MAXBO;i++) if(!bocache[i].bo){bocache[i].bo=bo;bocache[i].fb=fb;break;}
    return fb;
}

/* Set the GPU clock and make it stick. Measured on this kernel: writing min_freq / max_freq (or
 * "performance" when the governor already is "performance") changes the files and nothing else --
 * devfreq only re-evaluates when a governor STARTS. So write the limits (in the order that never
 * has min above max) and then switch the governor away and back. */
static int g_gpu_hot=0;      /* 1 while the thermal guard holds the GPU at 800 MHz */
/* ---- what the GPU is on THIS board (rx3-board.sh exports these; the defaults are the Orange Pi
 * 4 Pro's, so a presenter started without them behaves exactly as it always has there) ----
 *   RX3_GPU_DEVFREQ  devfreq directory ("" = leave the clock alone)
 *   RX3_GPU_HZ       clock to hold;  RX3_GPU_MID_HZ  the detour gpu_clock() takes (0 = none)
 *   RX3_GPU_COOL_HZ  clock while hot;  RX3_GPU_HOT_C  where hot starts
 *   RX3_GPU_TRIP_MC  passive trip to set on the GPU's thermal zone while we run (0 = leave it) */
static struct { char devfreq[160], tz[128]; long hz, mid, cool; int hot_mc, trip_mc, trip_back_mc; } GB;
static long env_l(const char *n,long d){ const char *e=getenv(n); return (e&&*e)?atol(e):d; }
static void gpu_board_init(void){
    const char *e=getenv("RX3_GPU_DEVFREQ");
    snprintf(GB.devfreq,sizeof GB.devfreq,"%s",e?e:"/sys/class/devfreq/1800000.gpu");
    GB.hz=env_l("RX3_GPU_HZ",1008000000L); GB.mid=env_l("RX3_GPU_MID_HZ",800000000L);
    GB.cool=env_l("RX3_GPU_COOL_HZ",800000000L);
    int c=(int)env_l("RX3_GPU_HOT_C",100); if(c<60||c>105) c=100; GB.hot_mc=c*1000;
    GB.trip_mc=(int)env_l("RX3_GPU_TRIP_MC",105000); GB.trip_back_mc=(int)env_l("RX3_GPU_TRIP_BACK_MC",90000);
    /* the GPU's thermal zone, by name: zone numbers differ from board to board */
    snprintf(GB.tz,sizeof GB.tz,"/sys/class/thermal/thermal_zone4");
    for(int z=0;z<16;z++){
        char p[96],t[48]={0}; snprintf(p,sizeof p,"/sys/class/thermal/thermal_zone%d/type",z);
        int f=open(p,O_RDONLY); if(f<0) continue;
        if(read(f,t,sizeof t-1)>0 && (strstr(t,"gpu")||strstr(t,"GPU"))){ snprintf(GB.tz,sizeof GB.tz,"/sys/class/thermal/thermal_zone%d",z); close(f); break; }
        close(f);
    }
    fprintf(stderr,"gpu-present: GPU clock %s hold %ld via %ld, cool %ld above %d C, zone %s\n",
            GB.devfreq[0]?GB.devfreq:"(left alone)",GB.hz,GB.mid,GB.cool,GB.hot_mc/1000,GB.tz);
}
/* The kernel's passive trip for the GPU zone (trip 1, 90 C in the A733's device tree): `mc`
 * millidegrees. Raised while we hold the GPU clock ourselves, put back on a clean exit. The
 * critical trip (shutdown) is never touched. */
static void gpu_trip(int mc){
    if(!GB.trip_mc) return;
    char p[160]; snprintf(p,sizeof p,"%s/trip_point_1_temp",GB.tz);
    int f=open(p,O_WRONLY);
    if(f<0) return;
    char b[16]; int n=snprintf(b,sizeof b,"%d",mc);
    if(write(f,b,n)!=n) fprintf(stderr,"gpu-present: could not set the GPU passive trip to %d\n",mc);
    close(f);
}
static long gpu_rd(const char *name){
    char p[200],b[24]={0}; snprintf(p,sizeof p,"%s/%s",GB.devfreq,name);
    int f=open(p,O_RDONLY); long v=0; if(f>=0){ if(read(f,b,sizeof b-1)>0) v=atol(b); close(f); } return v;
}
static void gpu_wr(const char *name,const char *val){
    char p[200]; snprintf(p,sizeof p,"%s/%s",GB.devfreq,name);
    int f=open(p,O_WRONLY); if(f>=0){ if(write(f,val,strlen(val))<0){} close(f); }
}
/* pin both limits to hz, in the order devfreq accepts (never min above max) */
static void gpu_range(long hz){
    char v[24]; snprintf(v,sizeof v,"%ld",hz);
    if(hz>=gpu_rd("max_freq")){ gpu_wr("max_freq",v); gpu_wr("min_freq",v); }
    else                      { gpu_wr("min_freq",v); gpu_wr("max_freq",v); }
}
/* Set the GPU clock.
 *
 * The vendor driver (pvrsrvkm, sunxi platform code, firmware-side "proactive DVFS") does not
 * simply do what devfreq is told. Mapped by hand on 2026-12-05, real clock read from clk_summary:
 *   - after some boots the clock is really on the 400 MHz parent (regulator 800 mV, 28.9 fps)
 *     while devfreq shows min = max = 1008 and the driver was given 1008 at probe: asking for
 *     1008 again does nothing, for minutes, whatever governor is restarted;
 *   - from THAT state, asking for 800 and then 1008 gave two real transitions at once
 *     (regulator to 960 mV, 57.7 fps). That is the sequence used here;
 *   - NEVER ask for 400: once the driver has really been sent to 400 it refuses every later
 *     request (600, 800, 1008; presenter running, paused, after glFinish; performance and
 *     userspace governors -- devfreq's target stays 400, the callback fails) until a reboot.
 *     Found the hard way while testing this very function.
 * Not understood beyond that; the loop re-checks every 2 s and repeats the sequence. */
static int g_gl_ready=0;
static void gpu_clock(long hz){
    if(!GB.devfreq[0] || hz<=0 || gpu_rd("max_freq")==0) return;   /* not ours to set, or no such node */
    if(!GB.mid){                                             /* a driver that does as it is told */
        gpu_wr("governor","performance"); gpu_range(hz); return;
    }
    if(hz<600000000L) return;                                /* the 400 MHz trap, see above */
    gpu_wr("governor","performance");
    /* ONE step per call, and the caller comes back every 2 s: asked for the intermediate and the
     * final frequency 50 ms apart, the clock stopped at the intermediate (800 MHz, 56 fps) and
     * stayed there while every later pass asked for 800 again first (first boot with this code). */
    /* ...and "at the intermediate, so ask for the final one" was not enough either: devfreq and
     * the driver both believed 1008 while the clock sat at 800, so that request was dropped like
     * the first. The request that works is the final frequency asked a while AFTER a different
     * one (by hand: 0.3 s apart). So while the clock is wrong, alternate: intermediate on one
     * call, final on the next, 2 s apart. */
    static long last_asked=0;
    long mid = hz==GB.mid ? 600000000L : GB.mid, cur=gpu_rd("cur_freq");
    if(cur==hz){ gpu_range(hz); last_asked=hz; return; }
    if(g_gl_ready) glFinish();
    last_asked = (last_asked==mid) ? hz : mid;
    gpu_range(last_asked);
}

/* A canvas rect (x0,y0)-(x1,y1) with texture rect (u0,v0)-(u1,v1), v = 0 at the canvas's top
 * edge, as four triangle-strip vertices {ndc x, ndc y, u, v} on a panel of PW x PH pixels. */
static void cquad(const struct layout *L,float PW,float PH,float x0,float y0,float x1,float y1,
                  float u0,float v0,float u1,float v1,float *o){
    const float cx[4]={x0,x0,x1,x1}, cy[4]={y1,y0,y1,y0}, uu[4]={u0,u0,u1,u1}, vv[4]={v1,v0,v1,v0};
    for(int k=0;k<4;k++){
        float u,v;                                   /* in the letterboxed footprint, canvas units */
        switch(L->rot){
            case 90:  u=(float)CANVAS_H-cy[k]; v=cx[k]; break;
            case 180: u=(float)CANVAS_W-cx[k]; v=(float)CANVAS_H-cy[k]; break;
            case 270: u=cy[k]; v=(float)CANVAS_W-cx[k]; break;
            default:  u=cx[k]; v=cy[k]; break;
        }
        float px=(float)L->ox+u*(float)L->sc, py=(float)L->oy+v*(float)L->sc;   /* panel row 0 = top */
        o[k*4]=2.0f*px/PW-1.0f; o[k*4+1]=1.0f-2.0f*py/PH; o[k*4+2]=uu[k]; o[k*4+3]=vv[k];
    }
}

int main(int argc,char**argv){
    const char *fbpath = argc>1 ? argv[1] : RX3_ROOT_PATH "/dev/fb0";
    const char *card   = argc>2 ? argv[2] : "/dev/dri/card0";
    signal(SIGTERM,onterm); signal(SIGINT,onterm); signal(SIGHUP,onterm); signal(SIGUSR1,ondump);

    /* ---- GPU clock. Measured 2026-12-04: the vendor devfreq governor (simple_ondemand) leaves the
     * PowerVR at its lowest point, 400 MHz of 1008, because at half the panel rate the GPU looks
     * only 46 % busy and the governor's threshold is 90 % -- so the presenter could never get back
     * to the full rate once any shader work pushed a frame past one refresh. That, not the
     * firmware and not the shader, was the "29 fps": same shader, 28.9 fps at 400 MHz and 57.7 at
     * 1008. Pin the top operating point for as long as we present. Best effort: on a kernel
     * without these files nothing happens. RX3_GPU_FREQ=0 leaves the governor alone. ---- */
    if(!getenv("RX3_GPU_FREQ")||atoi(getenv("RX3_GPU_FREQ"))){
        gpu_board_init();
        gpu_clock(GB.hz); gpu_trip(GB.trip_mc);
    }

    /* ---- the player's framebuffer. A regular file that our fbshim maps inside the firmware. ---- */
    int ffd=open(fbpath,O_RDONLY);
    if(ffd<0){fprintf(stderr,"gpu-present: open %s: %s\n",fbpath,strerror(errno));return 1;}
    const uint32_t *src=mmap(0,(size_t)SRCW*SRCH*4,PROT_READ,MAP_SHARED,ffd,0);
    if(src==MAP_FAILED){fprintf(stderr,"gpu-present: mmap fb: %s\n",strerror(errno));return 1;}

    /* ---- DRM ---- */
    int fd=open(card,O_RDWR|O_CLOEXEC);
    if(fd<0){fprintf(stderr,"gpu-present: open %s: %s\n",card,strerror(errno));return 1;}
    if(drmSetClientCap(fd,DRM_CLIENT_CAP_UNIVERSAL_PLANES,1)||
       drmSetClientCap(fd,DRM_CLIENT_CAP_ATOMIC,1)){
        fprintf(stderr,"gpu-present: no atomic/universal-planes cap\n");return 1;}

    drmModeRes *res=drmModeGetResources(fd);
    if(!res){fprintf(stderr,"gpu-present: GetResources failed\n");return 1;}
    drmModeConnector *conn=NULL;
    for(int i=0;i<res->count_connectors;i++){
        drmModeConnector *c=drmModeGetConnector(fd,res->connectors[i]);
        if(c&&c->connection==DRM_MODE_CONNECTED&&c->count_modes){conn=c;break;}
        if(c)drmModeFreeConnector(c);
    }
    if(!conn){fprintf(stderr,"gpu-present: no connected connector\n");return 1;}

    /* Mode choice matches the CPU path: the panel's preferred mode unless RX3_REFRESH=max, which
     * picks the highest refresh at the same resolution. Both were compared on the hardware and
     * look identical, so preferred is the default. */
    drmModeModeInfo mode=conn->modes[0];
    const char *rr=getenv("RX3_REFRESH");
    if(rr&&!strcmp(rr,"max")){
        double best=0;
        for(int k=0;k<conn->count_modes;k++){
            drmModeModeInfo *m=&conn->modes[k];
            if(m->hdisplay!=conn->modes[0].hdisplay||m->vdisplay!=conn->modes[0].vdisplay)continue;
            if(!m->htotal||!m->vtotal)continue;
            double hz=m->clock*1000.0/((double)m->htotal*m->vtotal);
            if(hz>best){best=hz;mode=*m;}
        }
    }
    const uint32_t PANW=mode.hdisplay, PANH=mode.vdisplay;
    double hz=mode.htotal&&mode.vtotal ? mode.clock*1000.0/((double)mode.htotal*mode.vtotal) : 0;

    uint32_t crtc_id=0;
    drmModeEncoder *enc = conn->encoder_id ? drmModeGetEncoder(fd,conn->encoder_id) : NULL;
    if(enc&&enc->crtc_id) crtc_id=enc->crtc_id;
    if(!crtc_id&&res->count_crtcs) crtc_id=res->crtcs[0];
    int crtc_idx=0;
    for(int i=0;i<res->count_crtcs;i++) if(res->crtcs[i]==crtc_id){crtc_idx=i;break;}

    uint32_t plane_id=0;
    drmModePlaneRes *pres=drmModeGetPlaneResources(fd);
    for(uint32_t i=0;pres&&i<pres->count_planes&&!plane_id;i++){
        drmModePlane *pl=drmModeGetPlane(fd,pres->planes[i]);
        if(!pl)continue;
        if(pl->possible_crtcs&(1u<<crtc_idx)){
            drmModeObjectProperties *props=drmModeObjectGetProperties(fd,pl->plane_id,DRM_MODE_OBJECT_PLANE);
            for(uint32_t j=0;props&&j<props->count_props;j++){
                drmModePropertyRes *pr=drmModeGetProperty(fd,props->props[j]);
                if(pr&&!strcmp(pr->name,"type")&&props->prop_values[j]==DRM_PLANE_TYPE_PRIMARY)
                    plane_id=pl->plane_id;
                if(pr)drmModeFreeProperty(pr);
            }
            if(props)drmModeFreeObjectProperties(props);
        }
        drmModeFreePlane(pl);
    }
    if(!plane_id){fprintf(stderr,"gpu-present: no primary plane for crtc %u\n",crtc_id);return 1;}

    /* property ids */
    uint32_t P_FB=0,P_CRTC=0,P_SX=0,P_SY=0,P_SW=0,P_SH=0,P_CX=0,P_CY=0,P_CW=0,P_CH=0;
    {
        drmModeObjectProperties *pp=drmModeObjectGetProperties(fd,plane_id,DRM_MODE_OBJECT_PLANE);
        for(uint32_t j=0;pp&&j<pp->count_props;j++){
            drmModePropertyRes *pr=drmModeGetProperty(fd,pp->props[j]); if(!pr)continue;
            if(!strcmp(pr->name,"FB_ID"))P_FB=pr->prop_id;
            else if(!strcmp(pr->name,"CRTC_ID"))P_CRTC=pr->prop_id;
            else if(!strcmp(pr->name,"SRC_X"))P_SX=pr->prop_id;
            else if(!strcmp(pr->name,"SRC_Y"))P_SY=pr->prop_id;
            else if(!strcmp(pr->name,"SRC_W"))P_SW=pr->prop_id;
            else if(!strcmp(pr->name,"SRC_H"))P_SH=pr->prop_id;
            else if(!strcmp(pr->name,"CRTC_X"))P_CX=pr->prop_id;
            else if(!strcmp(pr->name,"CRTC_Y"))P_CY=pr->prop_id;
            else if(!strcmp(pr->name,"CRTC_W"))P_CW=pr->prop_id;
            else if(!strcmp(pr->name,"CRTC_H"))P_CH=pr->prop_id;
            drmModeFreeProperty(pr);
        }
        if(pp)drmModeFreeObjectProperties(pp);
    }
    uint32_t P_MODE=0,P_ACTIVE=0,P_CONN_CRTC=0;
    {
        drmModeObjectProperties *pp=drmModeObjectGetProperties(fd,crtc_id,DRM_MODE_OBJECT_CRTC);
        for(uint32_t j=0;pp&&j<pp->count_props;j++){
            drmModePropertyRes *pr=drmModeGetProperty(fd,pp->props[j]); if(!pr)continue;
            if(!strcmp(pr->name,"MODE_ID"))P_MODE=pr->prop_id;
            else if(!strcmp(pr->name,"ACTIVE"))P_ACTIVE=pr->prop_id;
            drmModeFreeProperty(pr);
        }
        if(pp)drmModeFreeObjectProperties(pp);
        pp=drmModeObjectGetProperties(fd,conn->connector_id,DRM_MODE_OBJECT_CONNECTOR);
        for(uint32_t j=0;pp&&j<pp->count_props;j++){
            drmModePropertyRes *pr=drmModeGetProperty(fd,pp->props[j]); if(!pr)continue;
            if(!strcmp(pr->name,"CRTC_ID"))P_CONN_CRTC=pr->prop_id;
            drmModeFreeProperty(pr);
        }
        if(pp)drmModeFreeObjectProperties(pp);
    }
    if(!P_FB||!P_MODE||!P_ACTIVE){fprintf(stderr,"gpu-present: missing atomic properties\n");return 1;}
    uint32_t mode_blob=0;
    if(drmModeCreatePropertyBlob(fd,&mode,sizeof mode,&mode_blob)){
        fprintf(stderr,"gpu-present: CreatePropertyBlob: %s\n",strerror(errno));return 1;}

    /* ---- GBM + EGL ---- */
    struct gbm_device *gbm=gbm_create_device(fd);
    if(!gbm){fprintf(stderr,"gpu-present: gbm_create_device failed\n");return 1;}
    struct gbm_surface *gs=gbm_surface_create(gbm,PANW,PANH,GBM_FORMAT_XRGB8888,
                                              GBM_BO_USE_SCANOUT|GBM_BO_USE_RENDERING);
    if(!gs){fprintf(stderr,"gpu-present: gbm_surface_create: %s\n",strerror(errno));return 1;}

    PFNEGLGETPLATFORMDISPLAYEXTPROC getPD=
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getPD ? getPD(EGL_PLATFORM_GBM_KHR,gbm,NULL) : EGL_NO_DISPLAY;
    if(dpy==EGL_NO_DISPLAY){fprintf(stderr,"gpu-present: no GBM EGL display\n");return 1;}
    EGLint maj,min;
    if(!eglInitialize(dpy,&maj,&min)){fprintf(stderr,"gpu-present: eglInitialize failed\n");return 1;}
    eglBindAPI(EGL_OPENGL_ES_API);

    /* The config's native visual must equal the surface format or EGL rejects the window surface. */
    EGLint cfga[]={EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
                   EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_NONE};
    EGLConfig cfgs[64],cfg=0; EGLint ncfg=0;
    eglChooseConfig(dpy,cfga,cfgs,64,&ncfg);
    for(EGLint i=0;i<ncfg;i++){EGLint id=0;eglGetConfigAttrib(dpy,cfgs[i],EGL_NATIVE_VISUAL_ID,&id);
        if((uint32_t)id==GBM_FORMAT_XRGB8888){cfg=cfgs[i];break;}}
    if(!cfg){fprintf(stderr,"gpu-present: no EGL config with an XRGB8888 visual (%d configs)\n",ncfg);return 1;}
    EGLint ctxa[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    EGLContext ctx=eglCreateContext(dpy,cfg,EGL_NO_CONTEXT,ctxa);
    EGLSurface surf=eglCreateWindowSurface(dpy,cfg,(EGLNativeWindowType)gs,NULL);
    if(ctx==EGL_NO_CONTEXT||surf==EGL_NO_SURFACE){
        fprintf(stderr,"gpu-present: EGL context/surface failed (0x%x)\n",eglGetError());return 1;}
    if(!eglMakeCurrent(dpy,surf,surf,ctx)){fprintf(stderr,"gpu-present: makecurrent failed\n");return 1;}
    eglSwapInterval(dpy,0);        /* the atomic commit does the vsync pacing, not EGL */
    g_gl_ready=1;

    /* ---- chrome: drawn once on the CPU with the shared code, then uploaded as a texture.
     * It only changes when a button lights up or is pressed, so this costs nothing per frame
     * and needs no glyph atlas on the GPU. ---- */
    FT_Library ft;
    if(FT_Init_FreeType(&ft)||FT_New_Face(ft,"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",0,&face)){
        fprintf(stderr,"gpu-present: freetype init failed\n");return 1;}

    int sf=open(UI_STATE,O_RDWR|O_CREAT,0600);
    if(sf<0||ftruncate(sf,sizeof(struct ui_state))){fprintf(stderr,"gpu-present: ui_state\n");return 1;}
    struct ui_state *state=mmap(0,sizeof *state,PROT_READ|PROT_WRITE,MAP_SHARED,sf,0);
    if(state==MAP_FAILED){fprintf(stderr,"gpu-present: ui_state mmap\n");return 1;}
    if(state->magic!=0x52583333){*state=(struct ui_state){0x52583333,{1,.6,0,1,.5,.5},0,1,0,0,0,0};}
    /* CROSSFADER is OFF (THRU) by default and switched on from the touch strip. The state file
     * lives on disk and would otherwise carry last session's choice across a power cycle, so it is
     * reset once per boot -- the marker is in /run, which is empty after every boot -- and left
     * alone when only this presenter restarts. */
    if(access("/run/rx3-xfader-init",F_OK)){
        state->xfader_on=0;
        int mf=open("/run/rx3-xfader-init",O_WRONLY|O_CREAT,0644); if(mf>=0) close(mf);
    }

    /* The waveform rects, read from the same RX3_WAVE_RECT the CPU path uses. */
    struct cue_ov OV,OV2; cue_overlay_init(&OV,""); cue_overlay_init(&OV2,"2");
    /* RX3_RECOLOR=0 disables the palette remap and passes the player's own colours through,
     * which separates "the geometry is wrong" from "the recolor is wrong" in one run. */
    if(!getenv("RX3_RECOLOR")){ OV.rw=0; OV2.rw=0; fprintf(stderr,"gpu-present: recolor OFF\n"); }
    if(getenv("RX3_FB_LINEAR")){ FB_NEAREST=0; fprintf(stderr,"gpu-present: fb filter LINEAR (beat grid will wash out)\n"); }

    int dbg=getenv("RX3_GPU_DEBUG")!=0;
    GLuint prog_plain=mkprog(FS_PLAIN,"plain"), prog_fb=mkprog(dbg?FS_DBG:FS_FB,"fb");
    GLuint prog_own=mkprog(FS_OWN,"own");
    /* The firmware-data wave layer (fw_wave.h). Inert unless /root/pdj/rx3-gpu-on exists. */
    static struct fww FW; fww_init(&FW);
    /* Two builds of the wave shader (see FWW_LIN in fw_wave.h): [0] zoomed in, [1] zoomed out. */
    struct { GLuint prog; GLint win,opt,pal,cm,d0,d1,row,tk,ov; } FBW[2];
    for(int k=0;k<2;k++){
        GLuint pr=mkprog(k?fww_variant_lin():FS_FBW,k?"fbw-lin":"fbw");
        FBW[k].prog=pr; glUseProgram(pr);
        glUniform1i(glGetUniformLocation(pr,"tex"),0);
        glUniform1i(glGetUniformLocation(pr,"wv"),1);
        glUniform1i(glGetUniformLocation(pr,"bt"),2);
        FBW[k].win=glGetUniformLocation(pr,"fww_win"); FBW[k].opt=glGetUniformLocation(pr,"fww_opt");
        FBW[k].pal=glGetUniformLocation(pr,"fww_pal"); FBW[k].cm=glGetUniformLocation(pr,"fww_cm");
        FBW[k].d0=glGetUniformLocation(pr,"fww_d0");   FBW[k].d1=glGetUniformLocation(pr,"fww_d1");
        FBW[k].row=glGetUniformLocation(pr,"fww_row"); FBW[k].tk=glGetUniformLocation(pr,"fww_tk");
        FBW[k].ov=glGetUniformLocation(pr,"fww_ov");
    }
    /* RX3_FWW_AA: 2 (default) = our wave and ticks area-sampled, the firmware's few remaining
     * pixels in the window (cue marks) taken nearest -- one texture fetch less per pixel; 1 = those
     * area-sampled too; 0 = everything nearest, one column per pixel. */
    const float fww_aa=getenv("RX3_FWW_AA")?(float)atoi(getenv("RX3_FWW_AA")):2.f;
    /* RX3_FWW_LIN=0: never use the zoomed-out program (old mixing at every zoom), for comparing the
     * white flicker at zoom 2x and wider. */
    const int fww_lin=!(getenv("RX3_FWW_LIN")&&atoi(getenv("RX3_FWW_LIN"))==0);
    unsigned last_phase_sig=~0u;
    int fww_frames=0;
    GLuint tex_own=0; glGenTextures(1,&tex_own);
    glBindTexture(GL_TEXTURE_2D,tex_own);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,CANVAS_W,CANVAS_H,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
    static uint32_t own_canvas[1920*1200];
    struct og_bin { unsigned magic,ts; struct { unsigned loaded; char title[128],key[16]; unsigned trackno;
        float remain,dur,pos,tempo,bpm; unsigned quantize,master,hotcue,state; } d[2];
        float wpos,wdur,wwin,wper,wph; unsigned fxon,fxch,fxtime,fxbeat; char fxtype[24]; } __attribute__((packed));
    static struct og_bin OBS; static long long own_last; static unsigned own_sig;
    if(dbg)fprintf(stderr,"gpu-present: DEBUG shader (echoes the sampled colour inside the rects)\n");
    GLuint tex_chrome=mktex(CANVAS_W,CANVAS_H);
    /* WI-FI panel (wifi_panel.h): drawn on the CPU like the chrome, shown over the player's rect
     * while the touch bridge has it open. Costs nothing while closed. */
    GLuint tex_wifi=mktex(FB_W,FB_H); unsigned wifi_sig=0;
    static uint32_t wifi_canvas[CANVAS_W*CANVAS_H];
    if(!wifi_map()) fprintf(stderr,"gpu-present: no %s, WI-FI panel off\n",WIFI_SHM);
    if(!tut_map()) fprintf(stderr,"gpu-present: no %s, tutorial off\n",TUT_SHM);
    FT_New_Face(ft,"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",0,&face_reg);   /* body text; bold is used if missing */
    GLuint tex_fb[2]={mktex(SRCW,SRCH),mktex(SRCW,SRCH)};   /* two: see G1c -- one stalls the driver */

    /* TRIED AND REJECTED: uploading only the rows the player redrew. Measured on the hardware,
     * 20-25% of the 800 rows change during playback (155-198 of them, in 4 contiguous runs), so
     * it looked like an easy 75% off the upload. It made things WORSE -- 2.87 ms went to 3.7-4.0 ms
     * -- because finding the dirty rows means reading 4 MB of framebuffer and 4 MB of shadow copy
     * every frame, and that costs more than the upload it saves. Uploading the whole thing in one
     * call is the cheaper operation. Do not re-attempt without measuring.

    /* Rotation and placement live here and nowhere else. The canvas is 1920x1200 landscape; where
     * it lands on the panel is make_layout() from pi-controls.h -- the same function the touch
     * bridge uses, so what is drawn and what is touched cannot disagree. On the Orange Pi's
     * 1200x1920 panel that is a quarter turn at 1:1 (canvas (cx,cy) at panel (CANVAS_H-cy, cx)),
     * the mapping this code had hard-wired until the RK3399 port; a landscape panel gets no turn,
     * and a panel of another shape is letterboxed (black bars from glClear). */
    const struct layout LAY=make_layout((int)PANW,(int)PANH,rotation_for((int)PANW,(int)PANH));
    fprintf(stderr,"gpu-present: canvas %dx%d rotated %d on the %ux%u panel, scale %.4f, at %d,%d\n",
            CANVAS_W,CANVAS_H,LAY.rot,PANW,PANH,LAY.sc,LAY.ox,LAY.oy);
    float q_chrome[16], q_fb[16];
    cquad(&LAY,(float)PANW,(float)PANH, 0,0,CANVAS_W,CANVAS_H, 0,0,1,1, q_chrome);
    cquad(&LAY,(float)PANW,(float)PANH, FB_X,FB_Y,FB_X+FB_W,FB_Y+FB_H, 0,0,1,1, q_fb);
    GLuint prog_wave=mkprog(FS_WAVE,"wave");
    GLuint tex_cols=0; unsigned cols_nc=0; float cols_dur=0;
    GLuint vbo_wave; glGenBuffers(1,&vbo_wave);
    {
        /* canvas rect -> panel, same mapping as q_fb (the strip bug: canvas coords fed straight
         * to NDC drew the wave as a vertical band over the browse list) */
        float qw[16];
        cquad(&LAY,(float)PANW,(float)PANH, (float)OV.rx,(float)OV.ry,(float)(OV.rx+OV.rw),(float)(OV.ry+OV.rh), 0,0,1,1, qw);
        glBindBuffer(GL_ARRAY_BUFFER,vbo_wave);
        glBufferData(GL_ARRAY_BUFFER,sizeof qw,qw,GL_STATIC_DRAW);
    }
    /* the wave window alone: fb rect (win_x, win_y, 892x444) -> canvas -> panel, uv in fb space */
    GLuint vbo_win; glGenBuffers(1,&vbo_win);
    {
        float cx=(float)FB_X+FW.win_x*(float)FB_W/SRCW, cy=(float)FB_Y+FW.win_y*(float)FB_H/SRCH;
        float cw=(float)FWW_WIN_W*(float)FB_W/SRCW, ch=(float)FWW_WIN_H*(float)FB_H/SRCH;
        float u0=FW.win_x/SRCW, u1=(FW.win_x+FWW_WIN_W)/SRCW, t0=FW.win_y/SRCH, t1=(FW.win_y+FWW_WIN_H)/SRCH;
        float qv[16];
        cquad(&LAY,(float)PANW,(float)PANH, cx,cy,cx+cw,cy+ch, u0,t0,u1,t1, qv);
        glBindBuffer(GL_ARRAY_BUFFER,vbo_win);
        glBufferData(GL_ARRAY_BUFFER,sizeof qv,qv,GL_STATIC_DRAW);
    }
    /* RX3_FWW_FBO=1: shade the wave window ONCE PER FIREMWARE PIXEL (892x444) into a texture and
     * stretch that onto the panel, instead of once per panel pixel (1115x555 on a 1920x1200 canvas:
     * 56 % more runs of the expensive shader). For GPUs that cannot hold a refresh otherwise (Pipo,
     * Mali-T860: 45-52 fps direct). Linear stretch, so a one-pixel peak keeps its light wherever it
     * falls on the panel grid. Off by default: the 733 path is unchanged. */
    const int fww_farticks = getenv("RX3_FWW_FARTICKS") && atoi(getenv("RX3_FWW_FARTICKS"))==1;   /* beat ticks at the widest zooms too */
    const int fww_fbo = getenv("RX3_FWW_FBO") && atoi(getenv("RX3_FWW_FBO"))==1;
    GLuint prog_copy=0, tex_wfbo=0, fbo_w=0, vbo_wsrc=0, vbo_wdst=0;
    if(fww_fbo){
        prog_copy=mkprog(FS_COPY,"copy");
        glUseProgram(prog_copy); glUniform1i(glGetUniformLocation(prog_copy,"tex"),0);
        glGenTextures(1,&tex_wfbo); glBindTexture(GL_TEXTURE_2D,tex_wfbo);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,FWW_WIN_W,FWW_WIN_H,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1,&fbo_w); glBindFramebuffer(GL_FRAMEBUFFER,fbo_w);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex_wfbo,0);
        GLenum st=glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER,0);
        fprintf(stderr,"gpu-present: fw-wave: RX3_FWW_FBO=1, window shaded at %dx%d (status 0x%x)\n",FWW_WIN_W,FWW_WIN_H,st);
        /* into the texture: its row 0 is the window's top row (uv in fb space, as vbo_win) */
        float u0=FW.win_x/SRCW, u1=(FW.win_x+FWW_WIN_W)/SRCW, t0=FW.win_y/SRCH, t1=(FW.win_y+FWW_WIN_H)/SRCH;
        float qs[16]={-1,-1,u0,t0, 1,-1,u1,t0, -1,1,u0,t1, 1,1,u1,t1};
        glGenBuffers(1,&vbo_wsrc); glBindBuffer(GL_ARRAY_BUFFER,vbo_wsrc);
        glBufferData(GL_ARRAY_BUFFER,sizeof qs,qs,GL_STATIC_DRAW);
        /* onto the panel: the same rect as vbo_win, the whole texture over it */
        float cx=(float)FB_X+FW.win_x*(float)FB_W/SRCW, cy=(float)FB_Y+FW.win_y*(float)FB_H/SRCH;
        float cw=(float)FWW_WIN_W*(float)FB_W/SRCW, ch=(float)FWW_WIN_H*(float)FB_H/SRCH;
        float qd[16];
        cquad(&LAY,(float)PANW,(float)PANH, cx,cy,cx+cw,cy+ch, 0,0,1,1, qd);
        glGenBuffers(1,&vbo_wdst); glBindBuffer(GL_ARRAY_BUFFER,vbo_wdst);
        glBufferData(GL_ARRAY_BUFFER,sizeof qd,qd,GL_STATIC_DRAW);
    }
    GLuint vbo_chrome,vbo_fb;
    glGenBuffers(1,&vbo_chrome); glBindBuffer(GL_ARRAY_BUFFER,vbo_chrome);
    glBufferData(GL_ARRAY_BUFFER,sizeof q_chrome,q_chrome,GL_STATIC_DRAW);
    glGenBuffers(1,&vbo_fb); glBindBuffer(GL_ARRAY_BUFFER,vbo_fb);
    glBufferData(GL_ARRAY_BUFFER,sizeof q_fb,q_fb,GL_STATIC_DRAW);

    /* UTILITY SIGNATURE: "Cueline AIO, by feers77" in the empty top-right corner of the firmware's
     * UTILITY screen. The firmware draws that screen, so we recognise it by its title: a hash of
     * the fb pixels x 0..159, y 8..39 ("UTILITY", measured on the Pipo 2026-12-16, v1.20), and
     * draw a small opaque texture over the black band to its right. Any other screen: nothing.
     * RX3_NO_UTILSIG=1 turns it off. */
#define UTILSIG_HASH 0x895c9296u
#define UTILSIG_W 340
#define UTILSIG_H 48
#define UTILSIG_X (FB_X+FB_W-16-UTILSIG_W)
#define UTILSIG_Y (FB_Y+6)
    int util_open=0; const int util_enabled=!getenv("RX3_NO_UTILSIG");
    GLuint tex_util=mktex(UTILSIG_W,UTILSIG_H), vbo_util; glGenBuffers(1,&vbo_util);
    {
        static uint32_t ucv[1920*UTILSIG_H];
        uint32_t *save=frame; frame=ucv;
        label(UTILSIG_W/2,UTILSIG_H/2,"Cueline AIO, by feers77",18,0xc8873f);
        frame=save;
        glBindTexture(GL_TEXTURE_2D,tex_util);
        glPixelStorei(GL_UNPACK_ROW_LENGTH,1920);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,UTILSIG_W,UTILSIG_H,GL_RGBA,GL_UNSIGNED_BYTE,ucv);
        glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
        float qu[16];
        cquad(&LAY,(float)PANW,(float)PANH, UTILSIG_X,UTILSIG_Y,UTILSIG_X+UTILSIG_W,UTILSIG_Y+UTILSIG_H, 0,0,1,1, qu);
        glBindBuffer(GL_ARRAY_BUFFER,vbo_util);
        glBufferData(GL_ARRAY_BUFFER,sizeof qu,qu,GL_STATIC_DRAW);
    }

    glUseProgram(prog_fb);
    glUniform1i(glGetUniformLocation(prog_fb,"tex"),0);
    glUniform2f(glGetUniformLocation(prog_fb,"fborg"),(float)FB_X,(float)FB_Y);
    glUniform2f(glGetUniformLocation(prog_fb,"fbsize"),(float)FB_W,(float)FB_H);
    glUniform4f(glGetUniformLocation(prog_fb,"rect1"),(float)OV.rx,(float)OV.ry,(float)OV.rw,(float)OV.rh);
    glUniform4f(glGetUniformLocation(prog_fb,"rect2"),(float)OV2.rx,(float)OV2.ry,(float)OV2.rw,(float)OV2.rh);
    glUseProgram(prog_plain);
    glUniform1i(glGetUniformLocation(prog_plain,"tex"),0);
    glViewport(0,0,PANW,PANH);

    fprintf(stderr,"gpu-present: %s %ux%u @ %.3f Hz, crtc %u plane %u, GL %s\n",
            card,PANW,PANH,hz,crtc_id,plane_id,glGetString(GL_RENDERER));
    fprintf(stderr,"gpu-present: wave rects canvas (%d,%d %dx%d) (%d,%d %dx%d)\n",
            OV.rx,OV.ry,OV.rw,OV.rh,OV2.rx,OV2.ry,OV2.rw,OV2.rh);

    struct gbm_bo *prev_bo=NULL;
    int first=1, fcount=0, flipfail=0;
    unsigned last_chrome_sig=~0u;
    long long t_last=usnow();
    double c_last=cpu_ms();

    int late_frames=0; long long maxdt_us=0, prev_now=0;
    int cur_fb=0, fb_uploads=0;
    while(!g_quit){
        long long now=usnow();
        if(prev_now){ long long d=now-prev_now; if(d>maxdt_us) maxdt_us=d; if(d>26000) late_frames++; }
        prev_now=now;

        int fww_on=fww_tick(&FW,now);       /* also keeps the play positions fresh for the phase meter */
        if(FW.vinyl>=0 && state->vinyl_on!=(unsigned)FW.vinyl) state->vinyl_on=(unsigned)FW.vinyl;

        /* chrome, only when it would actually look different */
        refresh_btnstate(state,now);
        int pbeat[2]={fww_beat(&FW,0),fww_beat(&FW,1)};
        int pmaster = led_lit(5,1)?1:(led_lit(5,2)?2:0);
        unsigned psig=(unsigned)(pbeat[0]|pbeat[1]<<3|pmaster<<6);
        unsigned sig=(2166136261u^btnstate)*16777619u;
        sig=(sig^state->pressed)*16777619u;
        sig=(sig^(unsigned)ctl_present)*16777619u;
        if(g_wifi){ sig=(sig^g_wifi->connected)*16777619u; for(int i=0;i<16;i++) sig=(sig^(unsigned char)g_wifi->cur[i])*16777619u; }
        if(sig!=last_chrome_sig){
            last_chrome_sig=sig;
            frame=chrome;
            /* 0x101820, not black: the CPU presenter fills the canvas with this before drawing the
             * buttons, and the two must look identical. */
            chrome_background();
            for(int i=0;i<NBUTTONS;i++) drawbutton(i,(state->pressed&(1u<<i))!=0);
            draw_phase(pbeat,pmaster); last_phase_sig=psig;
            draw_controller_notice(ctl_present);
            glBindTexture(GL_TEXTURE_2D,tex_chrome);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,CANVAS_W,CANVAS_H,GL_RGBA,GL_UNSIGNED_BYTE,chrome);
        } else if(psig!=last_phase_sig){
            /* only the meter moved: redraw and upload just its rows (a few hundred KB, a handful
             * of times a second) instead of the whole 9 MB canvas */
            last_phase_sig=psig;
            frame=chrome; draw_phase(pbeat,pmaster); draw_controller_notice(ctl_present);
            glBindTexture(GL_TEXTURE_2D,tex_chrome);
            glPixelStorei(GL_UNPACK_ROW_LENGTH,CANVAS_W);
            glTexSubImage2D(GL_TEXTURE_2D,0,PHASE_X-PHASE_CAP,PHASE_Y,PHASE_W+PHASE_CAP,PHASE_H,GL_RGBA,GL_UNSIGNED_BYTE,
                            chrome+(size_t)PHASE_Y*CANVAS_W+(PHASE_X-PHASE_CAP));
            glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
        }

        /* the player's framebuffer */
        /* FRAME HANDSHAKE with the firmware (fbshim, RX3_FBSYNC=1), through two counters in
         * <root>/dev/shm/rx3-fbsync: [0] = frames the firmware has finished, [1] = the last one we
         * have copied. The picture is uploaded ONCE per finished firmware frame, and the firmware
         * waits for that copy before it starts drawing the next one. Why: on the Pipo the firmware
         * draws at 30 Hz on its own clock and this loop runs at the panel's 60; the two drifted
         * through each other every ~17 s, and for the ~6 s in which its blits and our 4 MB upload
         * fell on the same milliseconds (memory bandwidth, not CPU: 1416 MHz changed nothing) this
         * loop missed every other refresh. Now they never overlap, we upload half as often, and a
         * half-drawn frame is never shown. Without the file (other boards) nothing changes. */
        {
            static volatile unsigned *fbs; static unsigned fbs_last, fbs_same, fbs_try;
            if(!fbs && !(fbs_try++%120)){
                int sfd=open(RX3_ROOT_PATH "/dev/shm/rx3-fbsync",O_RDWR);
                if(sfd>=0){ void *m=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_SHARED,sfd,0); close(sfd);
                    if(m!=MAP_FAILED){ fbs=m; fprintf(stderr,"gpu-present: frame handshake with the firmware on\n"); } }
            }
            int up=1;
            if(fbs){
                unsigned sq=fbs[0];
                if(sq==fbs_last && fbs_same<30){ up=0; fbs_same++; }   /* at least twice a second regardless */
                else { fbs_last=sq; fbs_same=0; }
            }
            if(up){
                cur_fb^=1;
                glBindTexture(GL_TEXTURE_2D,tex_fb[cur_fb]);
                glTexSubImage2D(GL_TEXTURE_2D,0,0,0,SRCW,SRCH,GL_RGBA,GL_UNSIGNED_BYTE,src);
                if(fbs) fbs[1]=fbs_last;
                fb_uploads++;
                if(util_enabled){        /* is the firmware showing UTILITY? (see UTILITY SIGNATURE) */
                    unsigned h=2166136261u;
                    for(int y=8;y<40;y++){ const uint32_t *r=src+(size_t)y*SRCW;
                        for(int x=0;x<160;x++) h=(h^(r[x]&0xffffffu))*16777619u; }
                    util_open=(h==UTILSIG_HASH);
                }
            }
        }

        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(prog_plain);
        glBindBuffer(GL_ARRAY_BUFFER,vbo_chrome);
        glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
        glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
        glBindTexture(GL_TEXTURE_2D,tex_chrome);
        glDrawArrays(GL_TRIANGLE_STRIP,0,4);

        /* With the gate on and a drawable track loaded, the wave comes from the firmware's data
         * under the key colour (fw_wave.h); otherwise the stock recolor path, unchanged. */
        if(fww_on){
            /* Two passes. The whole picture with the plain blit; then ONLY the wave window with
             * the wave shader, drawn over it. The window is 39 % of the picture and its shader is
             * where the frame time goes (measured: plain blit holds 57.7 fps even at 400 MHz, the
             * window shader needed 1008 MHz with ~2 ms to spare), so nothing outside it should pay
             * for so much as its branch. Opaque over opaque: the tile renderer discards the
             * covered pixels of the first pass before shading them. */
            glUseProgram(prog_plain);
            glBindBuffer(GL_ARRAY_BUFFER,vbo_fb);
            glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
            glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
            glBindTexture(GL_TEXTURE_2D,tex_fb[cur_fb]);
            glDrawArrays(GL_TRIANGLE_STRIP,0,4);
            float v0[4],v1[4]; int r0,r1;
            fww_deck_uniforms(&FW.d[0],v0,&r0,FW.subpx); fww_deck_uniforms(&FW.d[1],v1,&r1,FW.subpx);
            const int fk = fww_lin && FW.subpx && fww_want_lin(&FW);
            const GLint U_D0=FBW[fk].d0,U_D1=FBW[fk].d1,U_PAL=FBW[fk].pal,U_CM=FBW[fk].cm,U_WIN=FBW[fk].win,U_OPT=FBW[fk].opt,U_ROW=FBW[fk].row,U_TK=FBW[fk].tk;
            glUseProgram(FBW[fk].prog);
            glUniform4fv(U_D0,1,v0); glUniform4fv(U_D1,1,v1);
            /* ZOOM 5 moves what the firmware drew in the window to twice its distance from the
             * playhead -- right for its cue marks, wrong for anything ELSE it puts there: with
             * SHORTCUT open the menu came out stretched and torn (operator, 2026-12-05). The
             * marks live in the rows at the band's edges; a menu covers the middle too. So look
             * at the middle of each deck's band in the firmware's picture: unless it is all key
             * colour there, something is over the window and nothing is moved. */
            float ov[2]={FW.d[0].ovs,FW.d[1].ovs};
            for(int d=0;d<2;d++){
                if(ov[d]==1.f) continue;
                int bad=0;
                for(int yy=0;yy<5&&!bad;yy++) for(int xx=0;xx<24;xx++){
                    int px=(int)FW.win_x+18+xx*37, py=(int)FW.win_y+d*FWW_DECK_H+50+yy*30;
                    const unsigned char *q=(const unsigned char*)src+((size_t)py*SRCW+px)*4;     /* B,G,R,x */
                    unsigned rr=q[2],gg=q[1],bb=q[0];
                    int wave_or_key = (bb>=54&&bb<=78&&rr<18&&gg<9);
                    if(!wave_or_key){ bad=1; break; }
                }
                if(bad) ov[d]=1.f;
            }
            glUniform2f(FBW[fk].ov,ov[0],ov[1]);
            { float pp[16][3]; memcpy(pp,FW.d[0].pal,sizeof FW.d[0].pal); memcpy(pp+8,FW.d[1].pal,sizeof FW.d[1].pal);
              glUniform3fv(U_PAL,16,&pp[0][0]);
              glUniform2f(U_CM,FW.d[0].cmode==2?1.f:0.f,FW.d[1].cmode==2?1.f:0.f); }
            glUniform4f(U_WIN,FW.win_x,FW.win_y,FW.ph_x,(float)FWW_DECK_H);
            /* While the thermal guard has the GPU at 800 MHz the full shader no longer fits a
             * refresh with both decks playing (measured: 54 fps). The one-column variant does, so
             * a hot board trades the area sampling for a steady frame rate until it has cooled. */
            glUniform2f(U_OPT,(g_gpu_hot&&fww_aa>0.f)?2.f:fww_aa,FW.subpx?(fww_farticks?2.f:1.f):0.f);   /* hot (800 MHz): keep the wave's area sampling -- without it the white flicker comes back every time the guard steps down -- and drop only the extra framebuffer taps */
            glUniform2f(U_ROW,(float)r0,(float)(FWW_DECK_ROWS+r1));
            { int t0,t1; float c0,c1; fww_tick_level(&FW.d[0],&t0,&c0); fww_tick_level(&FW.d[1],&t1,&c1);
              glUniform4f(U_TK,(float)t0,(float)(FWW_DECK_ROWS+t1),c0,c1); }
            glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D,FW.texb);
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D,FW.tex); glActiveTexture(GL_TEXTURE0);
            fww_frames++;
        } else
        glUseProgram(prog_fb);
        if(fww_on && fww_fbo){ glBindFramebuffer(GL_FRAMEBUFFER,fbo_w); glViewport(0,0,FWW_WIN_W,FWW_WIN_H); }
        glBindBuffer(GL_ARRAY_BUFFER,fww_on?(fww_fbo?vbo_wsrc:vbo_win):vbo_fb);
        glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
        glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
        glBindTexture(GL_TEXTURE_2D,tex_fb[cur_fb]);
        glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        if(fww_on && fww_fbo){
            /* the shaded window, stretched onto the panel */
            glBindFramebuffer(GL_FRAMEBUFFER,0); glViewport(0,0,PANW,PANH);
            glUseProgram(prog_copy);
            glBindBuffer(GL_ARRAY_BUFFER,vbo_wdst);
            glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
            glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
            glBindTexture(GL_TEXTURE_2D,tex_wfbo);
            glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        }

        /* HW own-wave from shm, when the reader publishes it */
        {
            struct cue_wave_hdr wh;
            int hw_off=open("/root/pdj/rx3-hwwave-off",O_RDONLY); if(hw_off>=0)close(hw_off);
            uint32_t nd=hw_off>=0?0:cue_overlay_snapshot(&OV,&wh);
            if(nd&&wh.dur_ms>0.f&&wh.win_ms>0.f){
                if(!tex_cols){ glGenTextures(1,&tex_cols); }
                if(wh.ncols!=cols_nc||wh.dur_ms!=cols_dur){
                    cols_nc=wh.ncols; cols_dur=wh.dur_ms;
                    unsigned tw=4096, rows=(cols_nc+tw-1)/tw;
                    glBindTexture(GL_TEXTURE_2D,tex_cols);
                    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
                    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,tw,rows,0,GL_RGBA,GL_UNSIGNED_BYTE,OV.cols);
                }
                float gper=0.f,gph=0.f;
                if(OV.gmap&&OV.gmap[0]>1.f){ gper=OV.gmap[0]; gph=OV.gmap[1]; }
                glUseProgram(prog_wave);
                glUniform1i(glGetUniformLocation(prog_wave,"cols"),0);
                glUniform4f(glGetUniformLocation(prog_wave,"wpos"),wh.pos_ms,wh.dur_ms,wh.win_ms,(float)cols_nc);
                glUniform4f(glGetUniformLocation(prog_wave,"wgrid"),gper,gph,OV.phead,(float)OV.rw);
                glUniform4f(glGetUniformLocation(prog_wave,"wsize"),4096.f,(float)((cols_nc+4095)/4096),(float)OV.rh,0.f);
                glBindBuffer(GL_ARRAY_BUFFER,vbo_wave);
                glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
                glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D,tex_cols);
                glDrawArrays(GL_TRIANGLE_STRIP,0,4);
            }
        }

        /* own full-deck render, gated: /root/pdj/rx3-owndeck-on. Redraw at 10Hz or on state change;
         * composed over the firmware fb window only while the gate exists. */
        {
            int gfd=open("/root/pdj/rx3-owndeck-on",O_RDONLY);
            if(gfd>=0){
                close(gfd);
                int sf=open("/dev/shm/rx3-ogstate.bin",O_RDONLY);
                if(sf>=0){
                    ssize_t n=read(sf,&OBS,sizeof OBS); close(sf);
                    if(n==(ssize_t)sizeof OBS && OBS.magic==0x474F3130){
                        unsigned sig=OBS.ts;
                        if(now-own_last>100000 || sig!=own_sig){
                            own_last=now; own_sig=sig;
                            uint32_t *save=frame; frame=own_canvas;
                            box(0,0,CANVAS_W,CANVAS_H,LR_BG);
                            struct og_deck d1,d2; memset(&d1,0,sizeof d1); memset(&d2,0,sizeof d2);
                            struct og_deck *ds[2]={&d1,&d2};
                            for(int i=0;i<2;i++){
                                ds[i]->loaded=OBS.d[i].loaded;
                                memcpy(ds[i]->title,OBS.d[i].title,128);
                                memcpy(ds[i]->key,OBS.d[i].key,16);
                                ds[i]->trackno=OBS.d[i].trackno;
                                ds[i]->remain_ms=OBS.d[i].remain; ds[i]->dur_ms=OBS.d[i].dur;
                                ds[i]->pos_ms=OBS.d[i].pos; ds[i]->tempo_pct=OBS.d[i].tempo;
                                ds[i]->bpm=OBS.d[i].bpm; ds[i]->quantize=OBS.d[i].quantize;
                                ds[i]->master=OBS.d[i].master; ds[i]->hotcue_lit=OBS.d[i].hotcue;
                                ds[i]->wave_pos_ms=OBS.wpos; ds[i]->wave_win_ms=OBS.wwin;
                                ds[i]->wave_per_ms=OBS.wper; ds[i]->wave_ph_ms=OBS.wph;
                                ds[i]->fx_on=OBS.fxon; ds[i]->fx_ch=OBS.fxch;
                                ds[i]->fx_time_ms=OBS.fxtime; ds[i]->fx_beat=OBS.fxbeat;
                                memcpy(ds[i]->fx_type,OBS.fxtype,24);
                            }
                            refresh_btnstate(state,now);
                            for(int i=0;i<NBUTTONS;i++)drawbutton(i,(state->pressed&(1u<<i))!=0);
                            og_deck_draw(&d1,&d2);
                            frame=save;
                            glBindTexture(GL_TEXTURE_2D,tex_own);
                            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,CANVAS_W,CANVAS_H,GL_RGBA,GL_UNSIGNED_BYTE,own_canvas);
                        }
                        glUseProgram(prog_own);
                        glUniform1i(glGetUniformLocation(prog_own,"tex"),0);
                        glBindBuffer(GL_ARRAY_BUFFER,vbo_fb);
                        glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
                        glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
                        glBindTexture(GL_TEXTURE_2D,tex_own);
                        glDrawArrays(GL_TRIANGLE_STRIP,0,4);
                    }
                }
            }
        }

        /* one overlay panel over the player's rect: WI-FI or the tutorial (same texture) */
        { int wopen=g_wifi&&g_wifi->open, topen=!wopen&&g_tut&&g_tut->open;
          if(wopen||topen){
            unsigned ws = wopen ? (((g_wifi->ui_gen*2654435761u)^(g_wifi->st_gen*40503u))|1u)
                                : (((g_tut->gen*2246822519u)^0x54555400u)|1u);
            if(ws!=wifi_sig){
                wifi_sig=ws;
                uint32_t *save=frame; frame=wifi_canvas;
                if(wopen) wifi_draw(g_wifi); else tut_draw(g_tut);
                frame=save;
                glBindTexture(GL_TEXTURE_2D,tex_wifi);
                glPixelStorei(GL_UNPACK_ROW_LENGTH,CANVAS_W);
                glTexSubImage2D(GL_TEXTURE_2D,0,0,0,FB_W,FB_H,GL_RGBA,GL_UNSIGNED_BYTE,
                                wifi_canvas+(size_t)FB_Y*CANVAS_W+FB_X);
                glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
            }
            glUseProgram(prog_plain);
            glBindBuffer(GL_ARRAY_BUFFER,vbo_fb);
            glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
            glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
            glBindTexture(GL_TEXTURE_2D,tex_wifi);
            glDrawArrays(GL_TRIANGLE_STRIP,0,4);
          } else {
            wifi_sig=0;
            if(util_open){
                glUseProgram(prog_plain);
                glBindBuffer(GL_ARRAY_BUFFER,vbo_util);
                glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
                glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
                glBindTexture(GL_TEXTURE_2D,tex_util);
                glDrawArrays(GL_TRIANGLE_STRIP,0,4);
            }
          }
        }

        if(g_dump){
            g_dump=0;
            /* Before the swap: afterwards the back buffer is undefined and the readback is junk. */
            unsigned char *px=malloc((size_t)PANW*PANH*4);
            if(px){
                glReadPixels(0,0,PANW,PANH,GL_RGBA,GL_UNSIGNED_BYTE,px);
                FILE *f=fopen("/tmp/gpu-present.ppm","wb");
                if(f){
                    fprintf(f,"P6\n%u %u\n255\n",PANW,PANH);
                    /* glReadPixels gives bottom-up rows; write top-down so it opens the right way up */
                    for(int y=(int)PANH-1;y>=0;y--){
                        const unsigned char *r=px+(size_t)y*PANW*4;
                        for(unsigned x=0;x<PANW;x++) fwrite(r+x*4,1,3,f);
                    }
                    fclose(f);
                    fprintf(stderr,"gpu-present: dumped /tmp/gpu-present.ppm\n");
                }
                free(px);
            }
        }

        if(!eglSwapBuffers(dpy,surf)){
            fprintf(stderr,"gpu-present: eglSwapBuffers failed (0x%x)\n",eglGetError());break;}
        struct gbm_bo *bo=gbm_surface_lock_front_buffer(gs);
        if(!bo){fprintf(stderr,"gpu-present: lock_front_buffer failed\n");break;}
        uint32_t fbid=fb_for_bo(fd,bo,PANW,PANH);
        if(!fbid){gbm_surface_release_buffer(gs,bo);break;}

        drmModeAtomicReq *req=drmModeAtomicAlloc();
        if(first){
            drmModeAtomicAddProperty(req,crtc_id,P_MODE,mode_blob);
            drmModeAtomicAddProperty(req,crtc_id,P_ACTIVE,1);
            if(P_CONN_CRTC)drmModeAtomicAddProperty(req,conn->connector_id,P_CONN_CRTC,crtc_id);
            if(P_CRTC)drmModeAtomicAddProperty(req,plane_id,P_CRTC,crtc_id);
            if(P_SX)drmModeAtomicAddProperty(req,plane_id,P_SX,0);
            if(P_SY)drmModeAtomicAddProperty(req,plane_id,P_SY,0);
            if(P_SW)drmModeAtomicAddProperty(req,plane_id,P_SW,(uint64_t)PANW<<16);
            if(P_SH)drmModeAtomicAddProperty(req,plane_id,P_SH,(uint64_t)PANH<<16);
            if(P_CX)drmModeAtomicAddProperty(req,plane_id,P_CX,0);
            if(P_CY)drmModeAtomicAddProperty(req,plane_id,P_CY,0);
            if(P_CW)drmModeAtomicAddProperty(req,plane_id,P_CW,PANW);
            if(P_CH)drmModeAtomicAddProperty(req,plane_id,P_CH,PANH);
        }
        drmModeAtomicAddProperty(req,plane_id,P_FB,fbid);
        /* Blocking commit: this is what paces us to the panel, and it is why real-time priority is
         * safe here -- we sleep in the kernel waiting for vblank rather than spinning. */
        int r=drmModeAtomicCommit(fd,req,first?DRM_MODE_ATOMIC_ALLOW_MODESET:0,NULL);
        drmModeAtomicFree(req);
        if(r){
            if(!flipfail++)fprintf(stderr,"gpu-present: atomic commit: %s%s\n",strerror(errno),
                                   first?" (on the initial modeset)":"");
            if(first){gbm_surface_release_buffer(gs,bo);break;}
        }
        first=0;

        /* Release only AFTER the new buffer is on screen, or the display would scan out a buffer
         * the GPU has already started reusing. */
        if(prev_bo) gbm_surface_release_buffer(gs,prev_bo);
        prev_bo=bo;
        fcount++;

        if(now-t_last>=2000000){
            double c=cpu_ms();
            fprintf(stderr,"gpu-present: %.1f fps, CPU %.2f ms/frame, fb %.1f/s%s%s\n",
                    fcount*1000000.0/(now-t_last), fcount?(c-c_last)/fcount:0.0,
                    fb_uploads*1000000.0/(now-t_last),
                    flipfail?" (commit errors)":"", fww_frames?" [fw-wave layer]":"");
            fb_uploads=0;
            /* scroll health, one line per report while the layer is on: frames that took more
             * than 1.5 refresh periods, and per deck the play rate the clock locked to, its worst
             * disagreement with the firmware and how many times it had to snap */
            if(fww_frames){
                fprintf(stderr,"gpu-present: scroll late=%d maxdt=%.1fms | d1 rate=%.4f err=%.1fms snaps=%u fwstall=%u/%.0fms | d2 rate=%.4f err=%.1fms snaps=%u fwstall=%u/%.0fms\n",
                        late_frames,maxdt_us/1000.0,
                        FW.d[0].rate,FW.d[0].st_maxerr,FW.d[0].st_snaps,FW.d[0].st_stalls,FW.d[0].st_maxgap,
                        FW.d[1].rate,FW.d[1].st_maxerr,FW.d[1].st_snaps,FW.d[1].st_stalls,FW.d[1].st_maxgap);
                for(int d=0;d<2;d++){ FW.d[d].st_maxerr=0; FW.d[d].st_snaps=0; FW.d[d].st_stalls=0; FW.d[d].st_maxgap=0; }
            }
            late_frames=0; maxdt_us=0;
            t_last=now; c_last=c; fcount=0; flipfail=0; fww_frames=0;
            /* Thermal guard for the pinned GPU clock -- a safety net, no longer a regulator.
             * It used to step down to 800 MHz at 88 C, which on this fanless board meant spending
             * a third of the time at 800, where the wave shader misses 4-13 frames every 2 s
             * (51-56 fps): the residual shimmer. Operator's decision 2026-12-05: hold 1008 MHz and
             * let it run hot. The kernel's critical trip (shutdown) is 110 C; its PASSIVE trip at
             * 90 C would throttle the GPU by itself, so gpu_trip() moves that one to 105 C while
             * we run. This guard steps down to 800 MHz at RX3_GPU_HOT_C (default 100) and returns
             * to 1008 seven degrees lower. */
            if((!getenv("RX3_GPU_FREQ")||atoi(getenv("RX3_GPU_FREQ"))) && GB.hz>0){
                static int hot=0; char tb[16]={0};
                char tzp[160]; snprintf(tzp,sizeof tzp,"%s/temp",GB.tz);
                int tf=open(tzp,O_RDONLY);
                if(tf>=0){ if(read(tf,tb,sizeof tb-1)>0){ int mc=atoi(tb);
                    const int hot_mc=GB.hot_mc;
                    int want = hot ? (mc<hot_mc-7000?0:1) : (mc>hot_mc?1:0);
                    /* Re-assert, not just set once: at boot the first write lands before the
                     * GPU's devfreq is ready and the governor quietly stays at 400 MHz (seen after
                     * the reboot test: 26 fps). Compare the clock we have with the one we want
                     * every report and write again when they differ. */
                    long curf=GB.devfreq[0]?gpu_rd("cur_freq"):0;
                    long wantf = want ? GB.cool : GB.hz;
                    if(want!=hot || (curf && curf!=wantf)){
                        if(want!=hot) fprintf(stderr,"gpu-present: GPU %d.%d C -> clock %ld MHz%s\n",mc/1000,mc%1000/100,wantf/1000000,want?" (cooling)":"");
                        else fprintf(stderr,"gpu-present: GPU clock was %ld MHz, wanted %ld: set again\n",curf/1000000,wantf/1000000);
                        hot=want; g_gpu_hot=hot; gpu_clock(wantf);
                    } } close(tf); }
            }
        }
    }

    gpu_trip(GB.trip_back_mc);
    fprintf(stderr,"gpu-present: exiting\n");
    fww_close(&FW);            /* hand the wave draw back to the firmware before we go */
    if(prev_bo) gbm_surface_release_buffer(gs,prev_bo);
    eglMakeCurrent(dpy,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroySurface(dpy,surf); eglDestroyContext(dpy,ctx); eglTerminate(dpy);
    gbm_surface_destroy(gs); gbm_device_destroy(gbm);
    drmModeDestroyPropertyBlob(fd,mode_blob);
    drmModeFreeConnector(conn); drmModeFreeResources(res);
    return 0;
}
