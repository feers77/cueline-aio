/* G1: can the PowerVR do our whole frame, and what does it cost the CPU?
 *
 * Does exactly the per-frame work the CPU compositor does today -- take the player's 1280x800
 * framebuffer, scale it into the 1600x1000 window of a 1920x1200 canvas, remap its three native
 * waveform colours to the Cueline palette, and rotate the result 90 degrees into the panel's
 * 1200x1920 orientation -- except on the GPU, where the scale and the rotation are free (they are
 * just texture coordinates and vertex positions) and the recolor is a fragment shader.
 *
 * SURFACELESS ON PURPOSE: it renders into an FBO and never touches KMS, so it cannot fight the
 * running compositor for the CRTC. The deck keeps playing while this measures.
 *
 * Reports GPU ms/frame and, separately, CPU ms/frame -- the second number is the point of the
 * exercise, since the goal is to give the CPU back to the rest of the system.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#define FBW 1280
#define FBH 800
#define PANW 1200
#define PANH 1920
#define FRAMES 300

static const char *VS =
"#version 300 es\n"
"layout(location=0) in vec2 pos;\n"
"layout(location=1) in vec2 uv;\n"
"out vec2 v_uv;\n"
"void main(){ v_uv=uv; gl_Position=vec4(pos,0.0,1.0); }\n";

/* The CPU version of this is a per-pixel if/else chain over the whole band. Here it is six
 * compares in a shader the GPU runs in parallel, which is the entire reason this is worth doing. */
static const char *FS =
"#version 300 es\n"
"precision mediump float;\n"
"uniform sampler2D tex;\n"
"in vec2 v_uv;\n"
"out vec4 frag;\n"
"const vec3 CUE_LOW  = vec3(0.0,0.341,0.918);\n"   /* #0057EA bass   */
"const vec3 CUE_MID2 = vec3(0.996,0.608,0.157);\n" /* #FE9B28 mids   */
"const vec3 CUE_HIGH = vec3(0.969,0.922,0.835);\n" /* #F7EBD5 highs  */
"void main(){\n"
"  vec4 c = texture(tex, v_uv);\n"
"  vec3 p = c.bgr;\n"                               /* fb is BGRA */
"  float r=p.r*255.0, g=p.g*255.0, b=p.b*255.0;\n"
"  vec3 o = p;\n"
"  if(r>190.0 && g>190.0 && b>170.0)            o = CUE_HIGH;\n"
"  else if(b>140.0 && b>r+60.0)                 o = CUE_LOW;\n"
"  else if(r>140.0 && g>50.0 && r>b+60.0 && b<120.0) o = CUE_MID2;\n"
"  frag = vec4(o,1.0);\n"
"}\n";

static GLuint mkshader(GLenum t, const char *src) {
    GLuint s = glCreateShader(t);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; glGetShaderInfoLog(s, sizeof log, NULL, log); fprintf(stderr, "shader: %s\n", log); exit(1); }
    return s;
}

static double now_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}
static double cpu_ms(void) {
    struct rusage u; getrusage(RUSAGE_SELF, &u);
    return (u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1000.0
         + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1000.0;
}

int main(void) {
    /* eglGetDisplay(EGL_DEFAULT_DISPLAY) fails here: there is no X and no default platform. The
     * surfaceless platform is the one eglinfo reports working, and it is what we want anyway --
     * this probe must never touch KMS while the real compositor owns the CRTC. */
#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif
    PFNEGLGETPLATFORMDISPLAYEXTPROC getPD =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getPD ? getPD(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL)
                           : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY) { fprintf(stderr, "no EGL display\n"); return 1; }
    EGLint maj, min;
    if (!eglInitialize(dpy, &maj, &min)) { fprintf(stderr, "eglInitialize failed\n"); return 1; }
    eglBindAPI(EGL_OPENGL_ES_API);
    /* No EGL_SURFACE_TYPE constraint: on the surfaceless platform we render into an FBO and
     * never create a surface, and asking for PBUFFER support can leave zero matching configs. */
    EGLint cfga[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    EGLConfig cfg = (EGLConfig)0; EGLint n = 0;
    EGLint total = 0; eglGetConfigs(dpy, NULL, 0, &total);
    if (!eglChooseConfig(dpy, cfga, &cfg, 1, &n) || n < 1) {
        /* The surfaceless platform can expose no config that satisfies colour-size constraints,
         * because there is no surface to have a colour format. EGL_KHR_no_config_context exists
         * for exactly this: the FBO we render into carries the format instead. */
        fprintf(stderr, "no matching config (%d configs total) -> trying EGL_NO_CONFIG_KHR\n", total);
        cfg = (EGLConfig)0;
    }
    EGLint ctxa[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxa);
    if (ctx == EGL_NO_CONTEXT) { fprintf(stderr, "no context\n"); return 1; }
    if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { fprintf(stderr, "makecurrent failed (no surfaceless?)\n"); return 1; }

    printf("GL_RENDERER: %s\nGL_VERSION : %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));

    GLuint tex; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, FBW, FBH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    GLuint ctex; glGenTextures(1, &ctex); glBindTexture(GL_TEXTURE_2D, ctex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, PANW, PANH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    GLuint fbo; glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ctex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fprintf(stderr, "fbo incomplete\n"); return 1; }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, mkshader(GL_VERTEX_SHADER, VS));
    glAttachShader(prog, mkshader(GL_FRAGMENT_SHADER, FS));
    glLinkProgram(prog);
    GLint ok = 0; glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; glGetProgramInfoLog(prog, sizeof log, NULL, log); fprintf(stderr, "link: %s\n", log); return 1; }
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "tex"), 0);

    /* The player's fb occupies x[160..1760) y[100..1100) of a 1920x1200 canvas; rotating that
     * canvas 90 degrees puts it at x[100..1100) y[160..1760) of the 1200x1920 panel. Baking the
     * rotation into these four vertices is the whole cost of what the G2D blit does in 4.4 ms. */
    const float x0 = 2.0f * 100.0f / PANW - 1.0f, x1 = 2.0f * 1100.0f / PANW - 1.0f;
    const float y0 = 2.0f * 160.0f / PANH - 1.0f, y1 = 2.0f * 1760.0f / PANH - 1.0f;
    const float quad[] = {
        /* pos        uv  (uv rotated 90 deg against pos) */
        x0, y0,  1.0f, 0.0f,
        x1, y0,  1.0f, 1.0f,
        x0, y1,  0.0f, 0.0f,
        x1, y1,  0.0f, 1.0f,
    };
    GLuint vbo; glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);

    unsigned char *src = malloc((size_t)FBW * FBH * 4);
    for (int i = 0; i < FBW * FBH; i++) {           /* stand-in for the player's fb */
        src[i*4+0] = (unsigned char)(i % 251);
        src[i*4+1] = (unsigned char)(i % 199);
        src[i*4+2] = (unsigned char)(i % 241);
        src[i*4+3] = 255;
    }

    glViewport(0, 0, PANW, PANH);
    /* warm-up: first frames pay for shader compilation and buffer allocation */
    for (int i = 0; i < 20; i++) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, FBW, FBH, GL_RGBA, GL_UNSIGNED_BYTE, src);
        glBindTexture(GL_TEXTURE_2D, tex);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glFinish();

    /* Decompose the per-frame CPU cost. A naive port measured 7.0 ms of CPU against the 8.5 ms
     * the CPU path costs today -- almost no win -- so it matters a great deal WHERE that goes:
     * if it is the texture upload, only zero-copy (importing the player's fb as a dmabuf) helps;
     * if it is glFinish spinning, the real compositor never pays it because KMS page flips do the
     * pacing instead. Three phases, same work, different parts switched off. */
    double w0, c0, w1, c1;
    double up_cpu, draw_cpu, all_cpu, all_wall;

    w0 = now_ms(); c0 = cpu_ms();
    for (int f = 0; f < FRAMES; f++) {
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, FBW, FBH, GL_RGBA, GL_UNSIGNED_BYTE, src);
    }
    glFinish();
    c1 = cpu_ms(); up_cpu = (c1 - c0) / FRAMES;

    c0 = cpu_ms();
    for (int f = 0; f < FRAMES; f++) {
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glFinish();
    c1 = cpu_ms(); draw_cpu = (c1 - c0) / FRAMES;

    w0 = now_ms(); c0 = cpu_ms();
    for (int f = 0; f < FRAMES; f++) {
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, FBW, FBH, GL_RGBA, GL_UNSIGNED_BYTE, src);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
    }
    w1 = now_ms(); c1 = cpu_ms();
    all_cpu = (c1 - c0) / FRAMES; all_wall = (w1 - w0) / FRAMES;

    printf("upload only  CPU/frame : %.2f ms   (4 MB glTexSubImage2D)\n", up_cpu);
    printf("draw only    CPU/frame : %.2f ms   (shader + rotate, no upload)\n", draw_cpu);
    printf("full+finish  CPU/frame : %.2f ms   wall %.2f ms\n", all_cpu, all_wall);
    printf("frames %d, %dx%d panel from %dx%d source; today's CPU path costs 8.5 ms/frame\n",
           FRAMES, PANW, PANH, FBW, FBH);
    return 0;
}
