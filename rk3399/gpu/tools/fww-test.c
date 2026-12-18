/* fww-test.c -- render the fw_wave.h layer off-screen on any GLES3 (Mesa llvmpipe is fine) from
 * synthetic firmware columns, so the pack + level + shader logic can be checked without the board.
 *
 *   gcc -O1 -o fww-test tools/fww-test.c -lEGL -lGLESv2 -lm
 *   ./fww-test POS_MS ZOOM_RAW out.rgba cols.bin     # 1280x800 RGBA, top-down; cols.bin = raw 16B/col x2 decks
 * tools/fww-ref.py renders the same frame the way the firmware's CPU code does and diffs them.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <math.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include "../rx3-handoff/fw_wave.h"

#define NCOLS 30000u
static const char *VS =
"#version 300 es\nlayout(location=0) in vec2 pos;layout(location=1) in vec2 uv;out vec2 v_uv;\n"
"void main(){ v_uv=uv; gl_Position=vec4(pos,0.0,1.0); }\n";

static GLuint sh(GLenum t,const char*s){GLuint h=glCreateShader(t);glShaderSource(h,1,&s,0);glCompileShader(h);
    GLint ok=0;glGetShaderiv(h,GL_COMPILE_STATUS,&ok);if(!ok){char l[4096];glGetShaderInfoLog(h,sizeof l,0,l);fprintf(stderr,"shader: %s\n",l);exit(1);}return h;}

/* deterministic synthetic track: three bands with different rhythms, a loop region, a grey region */
static void synth(uint8_t *raw,uint8_t *cue,int deck){
    static const uint32_t pal[3]={0x02bc,0xfd20,0xffff};
    for(uint32_t c=0;c<NCOLS;c++){
        uint8_t *r=raw+(size_t)c*16; memset(r,0,16); memset(cue+(size_t)c*16,0,16);
        double t=c/150.0;
        int h0=(int)(40*fabs(sin(t*6.283*2.0+deck))*(0.4+0.6*fabs(sin(t*0.7))));
        int h1=(int)(30*fabs(sin(t*6.283*3.1+1.0)));
        int h2=(int)(25*fabs(sin(t*6.283*7.3))*((c*2654435761u>>28)&1));
        if(getenv("FWW_SPIKES")){ int sp=(c%211==0); h0=sp?20:4; h1=sp?20:0; h2=sp?40:0; }   /* isolated one-column peaks */
        if(!getenv("FWW_SPIKES")&&(c/900)%7==3){h0=h1=h2=0;}                       /* a silent stretch */
        if(!getenv("FWW_SPIKES")&&(c/400)%5==1){h0=120;}                            /* taller than the 88 clamp */
        r[0]=(uint8_t)h0; r[1]=(uint8_t)h1; r[2]=(uint8_t)h2;
        for(int b=0;b<3;b++){ uint32_t v=pal[(b+deck)%3]; memcpy(r+4+b*4,&v,4); }
        if(c>=6000&&c<6600) cue[(size_t)c*16+0xc]=0x02;
        if(c>=9000&&c<9300) cue[(size_t)c*16+0xc]=0x04;
    }
}

int main(int argc,char**argv){
    if(argc<5){fprintf(stderr,"usage: fww-test POS_MS ZOOM_RAW out.rgba cols.bin [aa 0|1]\n");return 2;}
    uint32_t pos_ms=(uint32_t)atoi(argv[1]), zoom=(uint32_t)atoi(argv[2]);
    EGLDisplay dpy=eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,EGL_DEFAULT_DISPLAY,NULL);
    if(dpy==EGL_NO_DISPLAY||!eglInitialize(dpy,0,0)){fprintf(stderr,"no surfaceless EGL\n");return 1;}
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_NONE};
    EGLConfig cfg; EGLint n=0; eglChooseConfig(dpy,ca,&cfg,1,&n);
    EGLint xa[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    EGLContext ctx=eglCreateContext(dpy,cfg,EGL_NO_CONTEXT,xa);
    if(!eglMakeCurrent(dpy,EGL_NO_SURFACE,EGL_NO_SURFACE,ctx)){fprintf(stderr,"makecurrent\n");return 1;}
    fprintf(stderr,"GL %s / %s\n",glGetString(GL_RENDERER),glGetString(GL_VERSION));

    const int FBW=1280,FBH=800;
    /* FWW_PANEL=1: render at the panel's 1600x1000 (1.25x, as the presenter shows it); FWW_EST=ms
     * (fractional) scrolls by sub-pixels; FWW_OPTY = fww_opt.y (2 = linear-light mixing) */
    const int W=getenv("FWW_PANEL")?1600:1280,H=getenv("FWW_PANEL")?1000:800;
    GLuint fbo,ct; glGenFramebuffers(1,&fbo); glGenTextures(1,&ct);
    glBindTexture(GL_TEXTURE_2D,ct); glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,W,H,0,GL_RGBA,GL_UNSIGNED_BYTE,0);
    glBindFramebuffer(GL_FRAMEBUFFER,fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,ct,0);
    glViewport(0,0,W,H);

    static struct fww FW; fww_init(&FW);
    FILE *cf=fopen(argv[4],"wb");
    for(int d=0;d<2;d++){
        synth(FW.raw,FW.cue,d);
        fwrite(FW.raw,16,NCOLS,cf); fwrite(FW.cue,16,NCOLS,cf);
        FW.d[d].ncols=NCOLS;
        FW.d[d].nbeats=390; for(int i=0;i<390;i++){ FW.d[d].beat_ms[i]=(uint32_t)(i*469+120); FW.d[d].beat_type[i]=(uint8_t)(i%4+1); }
        int rows=fww_pack(&FW,d,NCOLS); if(!rows){fprintf(stderr,"pack failed\n");return 1;}
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D,FW.tex);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,d*FWW_DECK_ROWS,FWW_TW,rows,GL_RGBA,GL_UNSIGNED_BYTE,FW.pack);
        glPixelStorei(GL_UNPACK_ALIGNMENT,1);
        glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D,FW.texb);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,d*FWW_DECK_ROWS,FWW_TW,rows,GL_RED,GL_UNSIGNED_BYTE,FW.packb);
        FW.d[d].ready=1; FW.d[d].pos_ms=pos_ms+(uint32_t)d*7000; FW.d[d].zoom_raw=zoom;
    }
    fclose(cf);

    /* the "player framebuffer": BGRA, a dark UI colour everywhere, the key inside the wave window,
     * white beat ticks every 37 px and a black box that must NOT turn into wave */
    uint32_t *fb=malloc((size_t)FBW*FBH*4);
    for(int i=0;i<FBW*FBH;i++) fb[i]=0xff202428;
    for(int y=0;y<FWW_WIN_H;y++)for(int x=0;x<FWW_WIN_W;x++){
        uint32_t v=0xff080042;                               /* 0x0808 in RGB565 -> r8 g0 b66 */
        if(!getenv("FWW_SPIKES") && x%37==5 && (y%FWW_DECK_H)>=5 && (y%FWW_DECK_H)<111) v=0xffffffff;
        if(x>=600&&x<640&&y>=20&&y<60) v=0xff000000;
        fb[(y+(int)FW.win_y)*FBW+x+(int)FW.win_x]=v;
    }
    GLuint tfb; glActiveTexture(GL_TEXTURE0); glGenTextures(1,&tfb); glBindTexture(GL_TEXTURE_2D,tfb);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,FBW,FBH,0,GL_RGBA,GL_UNSIGNED_BYTE,fb);

    GLuint p=glCreateProgram(); glAttachShader(p,sh(GL_VERTEX_SHADER,VS)); glAttachShader(p,sh(GL_FRAGMENT_SHADER,(getenv("FWW_OPTY")&&atoi(getenv("FWW_OPTY"))==2)?fww_variant_lin():FS_FBW));
    glLinkProgram(p); GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok); if(!ok){fprintf(stderr,"link failed\n");return 1;}
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p,"tex"),0); glUniform1i(glGetUniformLocation(p,"wv"),1); glUniform1i(glGetUniformLocation(p,"bt"),2);
    glUniform4f(glGetUniformLocation(p,"fww_win"),FW.win_x,FW.win_y,FW.ph_x,(float)FWW_DECK_H);
    { float pp[16][3]; memcpy(pp,FW.d[0].pal,sizeof FW.d[0].pal); memcpy(pp+8,FW.d[1].pal,sizeof FW.d[1].pal);
      glUniform3fv(glGetUniformLocation(p,"fww_pal"),16,&pp[0][0]);
      glUniform2f(glGetUniformLocation(p,"fww_cm"),FW.d[0].cmode==2?1.f:0.f,FW.d[1].cmode==2?1.f:0.f); }
    glUniform2f(glGetUniformLocation(p,"fww_opt"),argc>5?(float)atof(argv[5]):0.f,getenv("FWW_OPTY")?(float)atof(getenv("FWW_OPTY")):0.f);
    glUniform2f(glGetUniformLocation(p,"fww_ov"),1.f,1.f);
    float v0[4],v1[4]; int r0,r1; int sub=getenv("FWW_EST")!=NULL;
    if(sub){ FW.d[0].est_ms=atof(getenv("FWW_EST")); FW.d[1].est_ms=FW.d[0].est_ms+7000.0; }
    fww_deck_uniforms(&FW.d[0],v0,&r0,sub); fww_deck_uniforms(&FW.d[1],v1,&r1,sub);
    glUniform4fv(glGetUniformLocation(p,"fww_d0"),1,v0); glUniform4fv(glGetUniformLocation(p,"fww_d1"),1,v1);
    glUniform2f(glGetUniformLocation(p,"fww_row"),(float)r0,(float)(FWW_DECK_ROWS+r1));
    { int t0,t1; float c0,c1; fww_tick_level(&FW.d[0],&t0,&c0); fww_tick_level(&FW.d[1],&t1,&c1);
      glUniform4f(glGetUniformLocation(p,"fww_tk"),(float)t0,(float)(FWW_DECK_ROWS+t1),c0,c1); }
    /* uv (0,0) = fb row 0 at the BOTTOM of the FBO, so glReadPixels row 0 = fb row 0: top-down out */
    const float q[]={-1,-1,0,0, 1,-1,1,0, -1,1,0,1, 1,1,1,1};
    GLuint vb; glGenBuffers(1,&vb); glBindBuffer(GL_ARRAY_BUFFER,vb); glBufferData(GL_ARRAY_BUFFER,sizeof q,q,GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
    glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
    glDrawArrays(GL_TRIANGLE_STRIP,0,4);
    uint8_t *out=malloc((size_t)W*H*4); glReadPixels(0,0,W,H,GL_RGBA,GL_UNSIGNED_BYTE,out);
    FILE *f=fopen(argv[3],"wb"); fwrite(out,4,(size_t)W*H,f); fclose(f);
    fprintf(stderr,"deck0 pos_px=%.0f scale=%.2f cell=%.0f row=%d | deck1 pos_px=%.0f row=%d\n",v0[0],v0[1],v0[3],r0,v1[0],r1);
    return 0;
}
