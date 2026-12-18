/* rx3-boot-menu: touch choice at boot between the two stacks that share this deck.
 *
 * Draws two big buttons on the panel (DRM dumb buffer, legacy modeset), reads the Waveshare
 * touch event device directly (before touch-bridge exists), and writes the choice:
 *   /run/rx3-mode-2  -> the stable 2-deck RX3 firmware stack (rx3-deck + watchdog presenter)
 *   /run/rx3-mode-4  -> the independent 4-deck project (its own services; this stack stays off)
 * Timeout (10s) without a touch = 2-deck, so unattended boots stay on the stable stack.
 * The watchdog only launches its presenter once /run/rx3-mode-2 exists, so there is never a
 * DRM-master fight with this menu.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/input.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm/drm_fourcc.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#define PANW 1200
#define PANH 1920

static long long now_us(void){
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (long long)t.tv_sec*1000000+t.tv_nsec/1000;
}

/* canvas 1920x1200 -> panel 1200x1920 (rotate 90): panel x = CANVAS_H - y - h, panel y = x */
static unsigned *fb;
static void box(int cx,int cy,int cw,int ch,unsigned col){
    int px0=PANH-cy-ch, py0=cx;
    for(int y=py0;y<py0+cw;y++)for(int x=px0;x<px0+ch;x++)
        if(x>=0&&x<PANW&&y>=0&&y<PANH) fb[y*PANW+x]=col;
}
static FT_Library ft; static FT_Face face;
static void text(int cx,int cy,const char *s,int px,unsigned col){
    if(FT_Set_Pixel_Sizes(face,0,px))return;
    int penx=cx;
    for(const unsigned char *p=(const unsigned char*)s;*p;p++){
        if(FT_Load_Char(face,*p,FT_LOAD_RENDER))continue;
        FT_GlyphSlot g=face->glyph;
        for(unsigned r=0;r<g->bitmap.rows;r++)for(unsigned c=0;c<g->bitmap.width;c++){
            unsigned a=g->bitmap.buffer[r*g->bitmap.width+c];
            if(!a)continue;
            int x=penx+g->bitmap_left+c, y=cy-g->bitmap_top+r;
            /* canvas point -> panel */
            int px_=PANH-y-1, py_=x;
            if(px_<0||px_>=PANW||py_<0||py_>=PANH)continue;
            unsigned *d=&fb[py_*PANW+px_];
            unsigned bg=*d;
            unsigned rr=((col>>16)&255)*a/255 + ((bg>>16)&255)*(255-a)/255;
            unsigned gg=((col>>8)&255)*a/255 + ((bg>>8)&255)*(255-a)/255;
            unsigned bb=(col&255)*a/255 + (bg&255)*(255-a)/255;
            *d=(rr<<16)|(gg<<8)|bb;
        }
        penx+=g->advance.x>>6;
    }
}

int main(int argc,char**argv){
    const char *card=argc>1?argv[1]:"/dev/dri/card0";
    const char *touch=argc>2?argv[2]:"/dev/input/event0";
    int fd=open(card,O_RDWR); if(fd<0){perror("card");return 1;}
    drmModeRes *res=drmModeGetResources(fd); if(!res){return 1;}
    drmModeConnector *conn=NULL;
    for(int i=0;i<res->count_connectors;i++){
        drmModeConnector *c=drmModeGetConnector(fd,res->connectors[i]);
        if(c&&c->connection==DRM_MODE_CONNECTED&&c->count_modes){conn=c;break;}
        if(c)drmModeFreeConnector(c);
    }
    if(!conn){fprintf(stderr,"no connector\n");return 1;}
    drmModeModeInfo mode=conn->modes[0];
    for(int i=0;i<conn->count_modes;i++)
        if(conn->modes[i].hdisplay==PANW&&conn->modes[i].vdisplay==PANH){mode=conn->modes[i];break;}
    drmModeEncoder *enc=conn->encoder_id?drmModeGetEncoder(fd,conn->encoder_id):NULL;
    int crtc=enc?enc->crtc_id:-1;
    if(crtc<0){
        for(int i=0;i<res->count_crtcs;i++){
            if(enc&&!(enc->possible_crtcs&(1<<i)))continue;
            crtc=res->crtcs[i];break;
        }
    }
    if(crtc<0){fprintf(stderr,"no crtc\n");return 1;}
    struct drm_mode_create_dumb cd={0}; cd.width=PANW; cd.height=PANH; cd.bpp=32;
    if(ioctl(fd,DRM_IOCTL_MODE_CREATE_DUMB,&cd)){perror("dumb");return 1;}
    uint32_t fbid=0;
    if(drmModeAddFB(fd,PANW,PANH,24,32,cd.pitch,cd.handle,&fbid)){perror("addfb");return 1;}
    struct drm_mode_map_dumb md={0}; md.handle=cd.handle;
    if(ioctl(fd,DRM_IOCTL_MODE_MAP_DUMB,&md)){perror("map");return 1;}
    fb=mmap(0,cd.size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,md.offset);
    if(fb==MAP_FAILED){perror("mmap");return 1;}
    memset(fb,0x10,cd.size);
    for(unsigned i=0;i<PANW*PANH;i++) fb[i]=0x00101820;

    if(FT_Init_FreeType(&ft)||FT_New_Face(ft,"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",0,&face)){
        fprintf(stderr,"freetype fail\n");return 1;
    }
    /* two buttons in canvas coords: left half = 2 decks, right half = 4 decks */
    box(160,300,760,600,0x001F3A5F);
    box(1000,300,760,600,0x003A2A1F);
    text(300,520,"2 DECKS",90,0x00FFFFFF);
    text(260,660,"RX3 firmware estable",44,0x009FC3E8);
    text(1140,520,"4 DECKS",90,0x00FFFFFF);
    text(1100,660,"proyecto independiente",44,0x00E8C39F);
    text(560,1050,"toca para elegir (10s = 2 decks)",40,0x00808080);

    drmModeSetCrtc(fd,crtc,fbid,0,0,&conn->connector_id,1,&mode);

    int tf=open(touch,O_RDONLY|O_NONBLOCK);
    int tmax_x=1919,tmax_y=1199;
    if(tf>=0){
        struct input_absinfo ax,ay;
        if(ioctl(tf,EVIOCGABS(ABS_X),&ax)==0&&ax.maximum>0)tmax_x=ax.maximum;
        if(ioctl(tf,EVIOCGABS(ABS_Y),&ay)==0&&ay.maximum>0)tmax_y=ay.maximum;
    }
    long long t0=now_us(); int choice=0; int cx=-1,cy=-1,down=0;
    while(now_us()-t0<10000000){
        struct input_event ev;
        while(tf>=0&&read(tf,&ev,sizeof ev)==(ssize_t)sizeof ev){
            if(ev.type==EV_ABS){
                if(ev.code==ABS_X||ev.code==ABS_MT_POSITION_X)cx=ev.value*1919/tmax_x;
                if(ev.code==ABS_Y||ev.code==ABS_MT_POSITION_Y)cy=ev.value*1199/tmax_y;
            }else if(ev.type==EV_KEY&&(ev.code==BTN_TOUCH||ev.code==BTN_LEFT)){
                down=ev.value;
                if(down&&cx>=0){
                    if(cx>=160&&cx<920&&cy>=300&&cy<900)choice=2;
                    else if(cx>=1000&&cx<1760&&cy>=300&&cy<900)choice=4;
                }
            }
        }
        if(choice)break;
        usleep(20000);
    }
    if(!choice)choice=2;
    char path[64]; snprintf(path,sizeof path,"/run/rx3-mode-%d",choice);
    int mf=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644); if(mf>=0){write(mf,"1\n",2);close(mf);}
    int lf=open("/run/rx3-boot-choice",O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(lf>=0){char b[8];int n=snprintf(b,sizeof b,"%d\n",choice);write(lf,b,n);close(lf);}
    fprintf(stderr,"rx3-boot-menu: choice=%d\n",choice);
    /* the mode files alone are not enough at boot: the 4deck units are conditioned on mode-4 and
     * would have been skipped before the menu wrote it, and the 2deck units must not run in mode 4.
     * Start/stop the chosen stack here; ordering (Before=) keeps this ahead of both. */
    if(choice==4)
        system("systemctl stop rx3-deck rx3-watchdog 2>/dev/null; systemctl start 4deck-present 4deckd 2>/dev/null");
    else
        system("systemctl stop 4deck-present 4deckd 2>/dev/null");
    /* leave the menu on screen until the chosen stack's presenter takes over */
    return 0;
}
