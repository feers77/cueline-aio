/* g2d-rotmap-probe: determine empirically how G2D ROT_90 maps a PARTIAL source rect to the
 * destination, so the presenter can rotate only the region that actually changed instead of the
 * whole 1920x1200 canvas every frame. Guessing the mapping would put the centre of the screen in
 * the wrong place, so this measures it: allocate our own src/dst dumb buffers (NOT the scanout
 * plane -- nothing here touches the display), blit one known block, then find where it landed.
 * Read-only with respect to anything the deck is using. */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <time.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
typedef struct { int32_t x,y; uint32_t w,h; } g2d_rect_t;
typedef struct { uint32_t x,y; } g2d_coor_t;
typedef struct { uint32_t w,h; } g2d_size_t;
typedef struct {
	int        bbuff;
	uint32_t   color;
	int        format;        /* g2d_fmt_enh */
	uint32_t   laddr[3];
	uint32_t   haddr[3];
	uint32_t   width;
	uint32_t   height;
	uint32_t   align[3];
	g2d_rect_t clip_rect;
	g2d_size_t resize;
	g2d_coor_t coor;
	int        gamut;         /* g2d_color_gmt */
	int        bpremul;
	uint8_t    alpha;
	int        mode;          /* g2d_alpha_mode_enh */
	int        fd;
	uint32_t   use_phy_addr;
	int        color_range;
} g2d_image_enh_t;
typedef struct { int flag_h; g2d_image_enh_t src_image_h, dst_image_h; } g2d_blt_h_t;
#define G2D_FORMAT_XRGB8888 4
#define G2D_ROT_90  0x00000100
#define G2D_ROT_180 0x00000200
#define G2D_ROT_270 0x00000300
#define G2D_ROT_0   0x00000400
#define G2D_GLOBAL_ALPHA 1
#define G2D_BT709 1
#define G2D_CMD_BITBLT_H 0x55
/* dma-buf CPU-access sync (flush the composited canvas out of CPU cache before the G2D DMA reads it) */
struct dma_buf_sync_t { uint64_t flags; };
#define DMA_BUF_SYNC_READ  (1<<0)
#define DMA_BUF_SYNC_WRITE (2<<0)
#define DMA_BUF_SYNC_START (0<<2)
#define DMA_BUF_SYNC_END   (1<<2)
#define DMA_BUF_IOCTL_SYNC _IOW('b', 0, struct dma_buf_sync_t)
#ifndef DRM_RDWR
#define DRM_RDWR O_RDWR
#endif
#ifndef DRM_CLOEXEC
#define DRM_CLOEXEC O_CLOEXEC
#endif

#define SW 1920
#define SH 1200
#define DW 1200
#define DH 1920
/* the region the presenter rewrites every frame: the firmware's scaled centre */
#define RX 160
#define RY 0
#define RW 1600
#define RH 1000
#define MARK 0x00ff00ffu

static int mkbuf(int fd,int w,int h,int *dfd,uint8_t **map,uint32_t *pitch,size_t *sz){
 struct drm_mode_create_dumb cd={0};cd.width=w;cd.height=h;cd.bpp=32;
 if(ioctl(fd,DRM_IOCTL_MODE_CREATE_DUMB,&cd)){perror("create_dumb");return -1;}
 *pitch=cd.pitch;*sz=cd.size;
 struct drm_prime_handle ph={0};ph.handle=cd.handle;ph.flags=O_RDWR|O_CLOEXEC;
 if(ioctl(fd,DRM_IOCTL_PRIME_HANDLE_TO_FD,&ph)){perror("prime");return -1;}
 *dfd=ph.fd;
 *map=mmap(0,cd.size,PROT_READ|PROT_WRITE,MAP_SHARED,ph.fd,0);
 if(*map==MAP_FAILED){perror("mmap");return -1;}
 return 0;
}

int main(void){
 int fd=open("/dev/dri/card0",O_RDWR|O_CLOEXEC);
 int g=open("/dev/g2d",O_RDWR|O_CLOEXEC);
 if(fd<0||g<0){fprintf(stderr,"open failed: %s\n",strerror(errno));return 1;}
 int sfd,dfd;uint8_t *smap,*dmap;uint32_t sp,dp;size_t ssz,dsz;
 if(mkbuf(fd,SW,SH,&sfd,&smap,&sp,&ssz))return 1;
 if(mkbuf(fd,DW,DH,&dfd,&dmap,&dp,&dsz))return 1;
 memset(smap,0,ssz);memset(dmap,0,dsz);
 /* mark exactly the region of interest in the source */
 for(int y=RY;y<RY+RH;y++){uint32_t*r=(uint32_t*)(smap+(size_t)y*sp);for(int x=RX;x<RX+RW;x++)r[x]=MARK;}
 struct dma_buf_sync_t sy;sy.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_WRITE;ioctl(sfd,DMA_BUF_IOCTL_SYNC,&sy);

 /* Test A: FULL source clip (what the presenter does today) with only the centre marked. The
  * destination bbox of the marker is then exactly where that region belongs on the panel --
  * which is what a partial blit has to target. Probing this beats deriving it: the first probe
  * already showed the hardware does NOT preserve absolute position (it rotates src_clip into the
  * ORIGIN of dst_clip), so the rotation direction cannot be inferred from the full-frame call. */
 g2d_blt_h_t b;memset(&b,0,sizeof b);b.flag_h=G2D_ROT_90;
 b.src_image_h.fd=sfd;b.src_image_h.format=G2D_FORMAT_XRGB8888;
 b.src_image_h.width=sp/4;b.src_image_h.height=SH;
 b.src_image_h.alpha=255;b.src_image_h.mode=G2D_GLOBAL_ALPHA;b.src_image_h.gamut=G2D_BT709;
 b.dst_image_h.fd=dfd;b.dst_image_h.format=G2D_FORMAT_XRGB8888;
 b.dst_image_h.width=dp/4;b.dst_image_h.height=DH;
 b.dst_image_h.alpha=255;b.dst_image_h.mode=G2D_GLOBAL_ALPHA;b.dst_image_h.gamut=G2D_BT709;

 b.src_image_h.clip_rect.x=0;b.src_image_h.clip_rect.y=0;
 b.src_image_h.clip_rect.w=SW;b.src_image_h.clip_rect.h=SH;
 b.dst_image_h.clip_rect.x=0;b.dst_image_h.clip_rect.y=0;
 b.dst_image_h.clip_rect.w=DW;b.dst_image_h.clip_rect.h=DH;
 if(ioctl(g,G2D_CMD_BITBLT_H,&b)){fprintf(stderr,"BITBLT_H(full) failed: %s\n",strerror(errno));return 2;}
 sy.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ;ioctl(dfd,DMA_BUF_IOCTL_SYNC,&sy);
 int ax0=1<<30,ay0=1<<30,ax1=-1,ay1=-1;long an=0;
 for(int y=0;y<DH;y++){uint32_t*r=(uint32_t*)(dmap+(size_t)y*dp);
  for(int x=0;x<DW;x++) if((r[x]&0xffffff)==(MARK&0xffffff)){
   an++;if(x<ax0)ax0=x;if(x>ax1)ax1=x;if(y<ay0)ay0=y;if(y>ay1)ay1=y;}}
 printf("src marked (%d,%d %dx%d) of full %dx%d\n",RX,RY,RW,RH,SW,SH);
 if(an==0){printf("A: marker not found\n");return 3;}
 printf("A full-blit dst bbox = (%d,%d %dx%d) px=%ld\n",ax0,ay0,ax1-ax0+1,ay1-ay0+1,an);

 /* Test B: partial source clip targeted at that rect. If the bbox matches A, the presenter can
  * blit only the centre and leave the chrome columns on the panel untouched. */
 memset(dmap,0,dsz);
 b.src_image_h.clip_rect.x=RX;b.src_image_h.clip_rect.y=RY;
 b.src_image_h.clip_rect.w=RW;b.src_image_h.clip_rect.h=RH;
 b.dst_image_h.clip_rect.x=ax0;b.dst_image_h.clip_rect.y=ay0;
 b.dst_image_h.clip_rect.w=ax1-ax0+1;b.dst_image_h.clip_rect.h=ay1-ay0+1;
 if(ioctl(g,G2D_CMD_BITBLT_H,&b)){fprintf(stderr,"BITBLT_H(partial) failed: %s\n",strerror(errno));return 2;}
 sy.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ;ioctl(dfd,DMA_BUF_IOCTL_SYNC,&sy);
 int bx0=1<<30,by0=1<<30,bx1=-1,by1=-1;long bn=0;
 for(int y=0;y<DH;y++){uint32_t*r=(uint32_t*)(dmap+(size_t)y*dp);
  for(int x=0;x<DW;x++) if((r[x]&0xffffff)==(MARK&0xffffff)){
   bn++;if(x<bx0)bx0=x;if(x>bx1)bx1=x;if(y<by0)by0=y;if(y>by1)by1=y;}}
 if(bn==0){printf("B: marker not found -- partial src clip unsupported\n");return 3;}
 printf("B partial    dst bbox = (%d,%d %dx%d) px=%ld\n",bx0,by0,bx1-bx0+1,by1-by0+1,bn);
 printf("MATCH: %s\n",(bx0==ax0&&by0==ay0&&bx1==ax1&&by1==ay1&&bn==an)?"YES":"NO");

 /* Does it actually cost less? If the G2D is dominated by fixed per-call overhead rather than
  * by pixels, the whole idea is worthless -- so measure before changing the presenter. */
 struct timespec t0,t1;int N=120;
 b.src_image_h.clip_rect.x=0;b.src_image_h.clip_rect.y=0;
 b.src_image_h.clip_rect.w=SW;b.src_image_h.clip_rect.h=SH;
 b.dst_image_h.clip_rect.x=0;b.dst_image_h.clip_rect.y=0;
 b.dst_image_h.clip_rect.w=DW;b.dst_image_h.clip_rect.h=DH;
 clock_gettime(CLOCK_MONOTONIC,&t0);
 for(int i=0;i<N;i++){ioctl(g,G2D_CMD_BITBLT_H,&b);sy.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ;ioctl(dfd,DMA_BUF_IOCTL_SYNC,&sy);}
 clock_gettime(CLOCK_MONOTONIC,&t1);
 double full=((t1.tv_sec-t0.tv_sec)*1e3+(t1.tv_nsec-t0.tv_nsec)/1e6)/N;
 b.src_image_h.clip_rect.x=RX;b.src_image_h.clip_rect.y=RY;
 b.src_image_h.clip_rect.w=RW;b.src_image_h.clip_rect.h=RH;
 b.dst_image_h.clip_rect.x=ax0;b.dst_image_h.clip_rect.y=ay0;
 b.dst_image_h.clip_rect.w=ax1-ax0+1;b.dst_image_h.clip_rect.h=ay1-ay0+1;
 clock_gettime(CLOCK_MONOTONIC,&t0);
 for(int i=0;i<N;i++){ioctl(g,G2D_CMD_BITBLT_H,&b);sy.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ;ioctl(dfd,DMA_BUF_IOCTL_SYNC,&sy);}
 clock_gettime(CLOCK_MONOTONIC,&t1);
 double part=((t1.tv_sec-t0.tv_sec)*1e3+(t1.tv_nsec-t0.tv_nsec)/1e6)/N;
 printf("timing: full %.2f ms/blit, centre-only %.2f ms/blit, saving %.2f ms\n",full,part,full-part);
 return 0;
}
