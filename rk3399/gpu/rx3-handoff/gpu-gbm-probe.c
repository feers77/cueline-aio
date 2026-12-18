/* G1c: can we get a SCANOUT-capable buffer the GPU renders into, on this driver?
 *
 * G1 proved the PowerVR can do our frame for 0.03 ms of CPU, but it rendered into an ordinary FBO
 * that nothing can display. The real compositor has to render into memory the display controller
 * can scan out. Two candidate routes, and the driver decides which one works:
 *
 *   A. GBM surface (gbm_surface_create with GBM_BO_USE_SCANOUT) -- the standard route. eglSwapBuffers
 *      hands back a gbm_bo whose handle/stride feed drmModeAddFB2.
 *   B. DRM dumb buffer exported as a dmabuf and imported as an EGLImage render target -- would let
 *      us reuse the existing presenter's buffers and atomic commit untouched, but PowerVR may
 *      refuse to render into a linear dumb buffer.
 *
 * Tries A, then B, and reports which produced a usable buffer plus what a frame costs.
 *
 * DOES NO MODESET. Creating buffers and rendering needs no DRM master, so the running compositor
 * keeps the CRTC and the deck keeps playing. Nothing here can black the panel.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <sys/resource.h>
#include <gbm.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define PANW 1200
#define PANH 1920
#define FBW  1280
#define FBH  800
#define FRAMES 200

static double now_ms(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1000.0+t.tv_nsec/1e6;}
static double cpu_ms(void){struct rusage u;getrusage(RUSAGE_SELF,&u);
    return (u.ru_utime.tv_sec+u.ru_stime.tv_sec)*1000.0+(u.ru_utime.tv_usec+u.ru_stime.tv_usec)/1000.0;}

static const char *VS =
"#version 300 es\n"
"layout(location=0) in vec2 pos;\nlayout(location=1) in vec2 uv;\nout vec2 v_uv;\n"
"void main(){ v_uv=uv; gl_Position=vec4(pos,0.0,1.0); }\n";
static const char *FS =
"#version 300 es\n precision mediump float;\n uniform sampler2D tex;\n in vec2 v_uv;\n out vec4 frag;\n"
"void main(){ vec4 c=texture(tex,v_uv); vec3 p=c.bgr;\n"
" float r=p.r*255.0,g=p.g*255.0,b=p.b*255.0; vec3 o=p;\n"
" if(r>190.0&&g>190.0&&b>170.0) o=vec3(0.969,0.922,0.835);\n"
" else if(b>140.0&&b>r+60.0) o=vec3(0.0,0.341,0.918);\n"
" else if(r>140.0&&g>50.0&&r>b+60.0&&b<120.0) o=vec3(0.996,0.608,0.157);\n"
" frag=vec4(o,1.0); }\n";

static GLuint mksh(GLenum t,const char*src){GLuint s=glCreateShader(t);glShaderSource(s,1,&src,NULL);
    glCompileShader(s);GLint ok=0;glGetShaderiv(s,GL_COMPILE_STATUS,&ok);
    if(!ok){char l[1024];glGetShaderInfoLog(s,sizeof l,NULL,l);fprintf(stderr,"shader: %s\n",l);exit(1);}return s;}

int main(void){
    int fd = open("/dev/dri/card0", O_RDWR|O_CLOEXEC);
    if(fd<0){fprintf(stderr,"open card0: %s\n",strerror(errno));return 1;}
    printf("card0 open (no master taken, no modeset -- compositor keeps the CRTC)\n");

    struct gbm_device *gbm = gbm_create_device(fd);
    if(!gbm){fprintf(stderr,"gbm_create_device failed\n");return 1;}
    printf("gbm backend: %s\n", gbm_device_get_backend_name(gbm));

    PFNEGLGETPLATFORMDISPLAYEXTPROC getPD =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getPD ? getPD(EGL_PLATFORM_GBM_KHR, gbm, NULL) : EGL_NO_DISPLAY;
    if(dpy==EGL_NO_DISPLAY){fprintf(stderr,"no GBM EGL display\n");return 1;}
    EGLint maj,min; if(!eglInitialize(dpy,&maj,&min)){fprintf(stderr,"eglInitialize failed\n");return 1;}
    eglBindAPI(EGL_OPENGL_ES_API);
    printf("EGL %d.%d on GBM\n",maj,min);

    /* ---- route A: GBM surface with SCANOUT ---- */
    EGLint cfga[]={EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
                   EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_NONE};
    EGLConfig cfgs[64]; EGLint ncfg=0;
    eglChooseConfig(dpy,cfga,cfgs,64,&ncfg);
    printf("route A: %d window configs\n",ncfg);

    struct gbm_surface *gs = gbm_surface_create(gbm,PANW,PANH,GBM_FORMAT_XRGB8888,
                                                GBM_BO_USE_SCANOUT|GBM_BO_USE_RENDERING);
    if(!gs){ printf("route A: gbm_surface_create(SCANOUT|RENDERING) FAILED (%s)\n",strerror(errno)); }
    else   { printf("route A: gbm_surface_create OK %dx%d XRGB8888\n",PANW,PANH); }
    if(!gs||!ncfg){fprintf(stderr,"route A unavailable; route B would be next\n");return 2;}

    /* Pick the config whose native visual matches the surface format, else EGL rejects the surface. */
    EGLConfig cfg=cfgs[0]; int found=0;
    for(EGLint i=0;i<ncfg;i++){EGLint id=0;eglGetConfigAttrib(dpy,cfgs[i],EGL_NATIVE_VISUAL_ID,&id);
        if((uint32_t)id==GBM_FORMAT_XRGB8888){cfg=cfgs[i];found=1;break;}}
    printf("route A: config with matching visual: %s\n",found?"yes":"no (using first)");

    EGLint ctxa[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    EGLContext ctx=eglCreateContext(dpy,cfg,EGL_NO_CONTEXT,ctxa);
    if(ctx==EGL_NO_CONTEXT){fprintf(stderr,"no context\n");return 1;}
    EGLSurface surf=eglCreateWindowSurface(dpy,cfg,(EGLNativeWindowType)gs,NULL);
    if(surf==EGL_NO_SURFACE){fprintf(stderr,"eglCreateWindowSurface failed (0x%x)\n",eglGetError());return 1;}
    if(!eglMakeCurrent(dpy,surf,surf,ctx)){fprintf(stderr,"makecurrent failed\n");return 1;}
    printf("GL_RENDERER: %s\n",glGetString(GL_RENDERER));
    eglSwapInterval(dpy,0);     /* we are not displaying; do not wait on anything */

    GLuint tex;glGenTextures(1,&tex);glBindTexture(GL_TEXTURE_2D,tex);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,FBW,FBH,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);

    GLuint prog=glCreateProgram();
    glAttachShader(prog,mksh(GL_VERTEX_SHADER,VS));
    glAttachShader(prog,mksh(GL_FRAGMENT_SHADER,FS));
    glLinkProgram(prog);
    GLint ok=0;glGetProgramiv(prog,GL_LINK_STATUS,&ok);
    if(!ok){char l[1024];glGetProgramInfoLog(prog,sizeof l,NULL,l);fprintf(stderr,"link: %s\n",l);return 1;}
    glUseProgram(prog);glUniform1i(glGetUniformLocation(prog,"tex"),0);

    const float x0=2.0f*100.0f/PANW-1.0f,x1=2.0f*1100.0f/PANW-1.0f;
    const float y0=2.0f*160.0f/PANH-1.0f,y1=2.0f*1760.0f/PANH-1.0f;
    const float quad[]={x0,y0,1,0, x1,y0,1,1, x0,y1,0,0, x1,y1,0,1};
    GLuint vbo;glGenBuffers(1,&vbo);glBindBuffer(GL_ARRAY_BUFFER,vbo);
    glBufferData(GL_ARRAY_BUFFER,sizeof quad,quad,GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
    glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);

    unsigned char*src=malloc((size_t)FBW*FBH*4);
    for(int i=0;i<FBW*FBH;i++){src[i*4]=i%251;src[i*4+1]=i%199;src[i*4+2]=i%241;src[i*4+3]=255;}
    glViewport(0,0,PANW,PANH);

    /* One frame, inspected: is what comes back actually scanout-able? */
    glBindTexture(GL_TEXTURE_2D,tex);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,0,FBW,FBH,GL_RGBA,GL_UNSIGNED_BYTE,src);
    glClear(GL_COLOR_BUFFER_BIT); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
    if(!eglSwapBuffers(dpy,surf)){fprintf(stderr,"eglSwapBuffers failed (0x%x)\n",eglGetError());return 1;}
    struct gbm_bo *bo = gbm_surface_lock_front_buffer(gs);
    if(!bo){fprintf(stderr,"lock_front_buffer failed -- nothing to scan out\n");return 1;}
    uint32_t handle=gbm_bo_get_handle(bo).u32, stride=gbm_bo_get_stride(bo);
    uint64_t mod=gbm_bo_get_modifier(bo);
    printf("scanout bo: handle=%u stride=%u (%ux%u) modifier=0x%llx\n",
           handle,stride,gbm_bo_get_width(bo),gbm_bo_get_height(bo),(unsigned long long)mod);
    /* The real test of "can the display controller use this": ask DRM to make an fb of it.
     * Needs no modeset. A linear modifier and a working AddFB2 mean route A is viable. */
    uint32_t fb=0, handles[4]={handle,0,0,0}, strides[4]={stride,0,0,0}, offs[4]={0,0,0,0};
    int r=drmModeAddFB2(fd,PANW,PANH,GBM_FORMAT_XRGB8888,handles,strides,offs,&fb,0);
    if(r){ printf("drmModeAddFB2: FAILED (%s) -- buffer is not scanout-able as-is\n",strerror(errno)); }
    else { printf("drmModeAddFB2: OK, fb_id=%u -- THE DISPLAY CONTROLLER CAN SCAN THIS OUT\n",fb);
           drmModeRmFB(fd,fb); }
    gbm_surface_release_buffer(gs,bo);

    /* cost per frame, swap included */
    for(int i=0;i<10;i++){glClear(GL_COLOR_BUFFER_BIT);glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        eglSwapBuffers(dpy,surf);
        struct gbm_bo*b=gbm_surface_lock_front_buffer(gs);if(b)gbm_surface_release_buffer(gs,b);}
    /* Where does the CPU time go on THIS route? Route A measured 6.47 ms against the CPU path's
     * 8.5 ms -- only a quarter saved, which is not worth an architecture change on its own. The
     * draw itself was already proven free (0.03 ms), so the cost is upload and/or swap. Only the
     * breakdown says whether zero-copy alone fixes it or the swap is a second problem. */
    double c0,c1,w0,w1,up=0,swap=0,all=0,allw=0;

    c0=cpu_ms();
    for(int f=0;f<FRAMES;f++){
        src[(f*7919)%(FBW*FBH*4)]^=0x5a;
        glBindTexture(GL_TEXTURE_2D,tex);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,FBW,FBH,GL_RGBA,GL_UNSIGNED_BYTE,src);
    }
    glFinish(); c1=cpu_ms(); up=(c1-c0)/FRAMES;

    c0=cpu_ms();
    for(int f=0;f<FRAMES;f++){
        glClear(GL_COLOR_BUFFER_BIT); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        eglSwapBuffers(dpy,surf);
        struct gbm_bo*b=gbm_surface_lock_front_buffer(gs); if(b) gbm_surface_release_buffer(gs,b);
    }
    c1=cpu_ms(); swap=(c1-c0)/FRAMES;

    w0=now_ms(); c0=cpu_ms();
    for(int f=0;f<FRAMES;f++){
        src[(f*7919)%(FBW*FBH*4)]^=0x5a;
        glBindTexture(GL_TEXTURE_2D,tex);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,FBW,FBH,GL_RGBA,GL_UNSIGNED_BYTE,src);
        glClear(GL_COLOR_BUFFER_BIT); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        eglSwapBuffers(dpy,surf);
        struct gbm_bo*b=gbm_surface_lock_front_buffer(gs); if(b) gbm_surface_release_buffer(gs,b);
    }
    w1=now_ms(); c1=cpu_ms(); all=(c1-c0)/FRAMES; allw=(w1-w0)/FRAMES;

    /* 3.18 + 0.84 = 4.02, but interleaved they cost 6.35. The extra ~2.3 ms is the driver
     * synchronising: we overwrite the very texture the GPU is still reading for the previous
     * frame, so it must either stall or shadow-copy the thing. Alternating two textures means the
     * upload never touches the one in flight. If this phase lands near 4 ms, that is the cause. */
    GLuint tex2; glGenTextures(1,&tex2); glBindTexture(GL_TEXTURE_2D,tex2);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,FBW,FBH,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    GLuint pair[2]={tex,tex2};
    double dbl, dblw;
    w0=now_ms(); c0=cpu_ms();
    for(int f=0;f<FRAMES;f++){
        src[(f*7919)%(FBW*FBH*4)]^=0x5a;
        glBindTexture(GL_TEXTURE_2D,pair[f&1]);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,FBW,FBH,GL_RGBA,GL_UNSIGNED_BYTE,src);
        glClear(GL_COLOR_BUFFER_BIT); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        eglSwapBuffers(dpy,surf);
        struct gbm_bo*b=gbm_surface_lock_front_buffer(gs); if(b) gbm_surface_release_buffer(gs,b);
    }
    w1=now_ms(); c1=cpu_ms(); dbl=(c1-c0)/FRAMES; dblw=(w1-w0)/FRAMES;

    printf("upload only      CPU/frame: %.2f ms  (4 MB glTexSubImage2D)\n",up);
    printf("draw+swap only   CPU/frame: %.2f ms  (no upload)\n",swap);
    printf("full (1 texture) CPU/frame: %.2f ms  wall %.2f ms   [CPU path today: 8.5 ms]\n",all,allw);
    printf("full (2 textures)CPU/frame: %.2f ms  wall %.2f ms  <- no sync stall\n",dbl,dblw);
    return 0;
}
