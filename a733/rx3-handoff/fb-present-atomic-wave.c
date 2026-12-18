/* fb-present-atomic.c -- tear-free presenter via DRM ATOMIC (sunxi-drm is atomic; legacy page-flip crashes).
 * CPU-composites firmware fb0 + chrome into a WxH canvas, writes it to one of two dumb buffers, atomic-commits
 * the plane FB_ID with PAGE_FLIP_EVENT -> flip at panel vblank (no tearing). Telemetry (no camera): PRESENT_FPS
 * (commits/sec) + CONTENT_FPS (firmware fb0 region change rate). On SIGTERM/SIGINT it restores the fbdev's plane
 * fb so a supervisor can hand the display back to the old fb-present cleanly (never a black screen). Raw DRM uapi. */
#include <stdint.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <signal.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include "pi-controls.h"
#include "cueline_overlay.h"   /* Cueline STACKED 3-band waveform overlay (reads /dev/shm/rx3-wave) */
#ifndef DRM_PLANE_TYPE_PRIMARY
#define DRM_PLANE_TYPE_PRIMARY 1
#endif

/* ---- sunxi G2D enhanced-API uapi (minimal inline defs, layout-matched to bsp sunxi-g2d.h) ----
 * The 90deg canvas->panel rotation (the CPU hog) is offloaded to the G2D 2D engine: the composited
 * 1920x1200 canvas is copied into a CMA dma-buf, then G2D_CMD_BITBLT_H rotates it (ROT_90) straight
 * into the scanout dumb buffer. Frees the A76 cores -> 60fps. Falls back to the CPU tiled blit if the
 * G2D device / ioctl is unavailable (RX3_NO_G2D=1 forces the CPU path). */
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

#include "chrome_render.h"   /* canvas, box/label, button state + drawing (shared with gpu-present.c) */

/* fbdev-restore-on-exit: pre-built atomic commit back to the fbdev plane fb, issued by the signal handler. */
static int g_fd=-1;static struct drm_mode_atomic g_rat;static uint32_t g_robjs[4],g_rcprops[4],g_rpids[64];static uint64_t g_rpvals[64];static int g_have_restore=0;
static void onterm(int s){char b[12]={'S','I','G',' ','0'+(s/10)%10,'0'+s%10,'\n'};write(2,b,7);if(g_fd>=0&&g_have_restore)ioctl(g_fd,DRM_IOCTL_MODE_ATOMIC,&g_rat);_exit(0);}

static uint32_t find_prop(int fd,uint32_t obj,uint32_t type,const char*name,uint64_t*val){
 struct drm_mode_obj_get_properties g={0};g.obj_id=obj;g.obj_type=type;
 if(ioctl(fd,DRM_IOCTL_MODE_OBJ_GETPROPERTIES,&g))return 0;
 uint32_t ids[512];uint64_t vals[512];uint32_t n=g.count_props>512?512:g.count_props;
 g.props_ptr=(uint64_t)ids;g.prop_values_ptr=(uint64_t)vals;g.count_props=n;
 if(ioctl(fd,DRM_IOCTL_MODE_OBJ_GETPROPERTIES,&g))return 0;
 for(uint32_t i=0;i<g.count_props&&i<n;i++){struct drm_mode_get_property p={0};p.prop_id=ids[i];
  if(ioctl(fd,DRM_IOCTL_MODE_GETPROPERTY,&p))continue;
  if(!strcmp(p.name,name)){if(val)*val=vals[i];return ids[i];}}
 return 0;
}

int main(int argc,char**argv){
 setvbuf(stderr,NULL,_IONBF,0);
 if(argc<2)return 2;
 int src=open(argv[1],O_RDONLY);if(src<0){perror(argv[1]);return 1;}
 uint32_t *s=mmap(0,1280*800*4,PROT_READ,MAP_SHARED,src,0);if(s==MAP_FAILED){perror("mmap src");return 1;}
 /* RX3_DB=<path>: tear-free double-buffered source. The renderer writes alternating 1280x800 buffers and flips a
  * header index; we read that index each frame and composite from the stable (fully-written) buffer -> no mid-write tear. */
 const size_t DB_FBSZ=1280*800*4, DB_HDR=64; volatile int *db_idx=0; uint8_t *db_base=0;
 {const char*dbp=getenv("RX3_DB"); if(dbp&&*dbp){int dfd=open(dbp,O_RDWR); if(dfd>=0){uint8_t*m=mmap(0,DB_HDR+2*DB_FBSZ,PROT_READ,MAP_SHARED,dfd,0); if(m!=MAP_FAILED){db_base=m;db_idx=(volatile int*)m;fprintf(stderr,"db: double-buffered source %s\n",dbp);} else perror("db mmap");}}}
 const char*card=argc>2?argv[2]:"/dev/dri/card0";
 int fd=open(card,O_RDWR|O_CLOEXEC);if(fd<0){perror(card);return 1;}
 ioctl(fd,DRM_IOCTL_SET_MASTER,0);
 struct drm_set_client_cap cap1={DRM_CLIENT_CAP_UNIVERSAL_PLANES,1};ioctl(fd,DRM_IOCTL_SET_CLIENT_CAP,&cap1);
 struct drm_set_client_cap cap2={DRM_CLIENT_CAP_ATOMIC,1};if(ioctl(fd,DRM_IOCTL_SET_CLIENT_CAP,&cap2)){fprintf(stderr,"no atomic cap\n");return 1;}

 uint64_t crtcs[32],conns[32],encs[32],fbs[32];
 struct drm_mode_card_res res={0};if(ioctl(fd,DRM_IOCTL_MODE_GETRESOURCES,&res)){perror("getres");return 1;}
 res.fb_id_ptr=(uint64_t)fbs;res.crtc_id_ptr=(uint64_t)crtcs;res.connector_id_ptr=(uint64_t)conns;res.encoder_id_ptr=(uint64_t)encs;
 if(res.count_crtcs>32)res.count_crtcs=32;if(res.count_connectors>32)res.count_connectors=32;if(res.count_encoders>32)res.count_encoders=32;if(res.count_fbs>32)res.count_fbs=32;
 if(ioctl(fd,DRM_IOCTL_MODE_GETRESOURCES,&res)){perror("getres2");return 1;}

 uint32_t conn_id=0,enc_id=0;struct drm_mode_modeinfo mode;int gotmode=0;
 for(unsigned i=0;i<res.count_connectors;i++){
  struct drm_mode_get_connector c={0};c.connector_id=conns[i];
  if(ioctl(fd,DRM_IOCTL_MODE_GETCONNECTOR,&c))continue;
  if(c.connection!=1||!c.count_modes)continue;
  struct drm_mode_modeinfo modes[64];unsigned n=c.count_modes>64?64:c.count_modes;
  struct drm_mode_get_connector c2={0};c2.connector_id=conns[i];c2.modes_ptr=(uint64_t)modes;c2.count_modes=n;
  if(ioctl(fd,DRM_IOCTL_MODE_GETCONNECTOR,&c2))continue;
  mode=modes[0];
  /* The panel's preferred mode is not its fastest. modes[0] here is 1200x1920 @ 57.667 Hz while
   * the EDID also advertises the same resolution at 59.712 Hz, and because the commit is blocking
   * and vsync-paced the preferred mode is a hard ceiling on presented frames -- measured at
   * exactly 57.7 fps with under 1 ms of work per frame, i.e. the pipeline was never the limit.
   * RX3_REFRESH=max picks the fastest mode of the SAME resolution; never a different one, since
   * the whole canvas geometry is built around it. Off by default: a mode the panel advertises but
   * does not actually drive leaves a dark screen, and the way back is a restart. */
  const char*rr=getenv("RX3_REFRESH");
  if(rr&&!strcmp(rr,"max")){
   double best=0;
   for(unsigned k=0;k<n;k++){
    if(modes[k].hdisplay!=modes[0].hdisplay||modes[k].vdisplay!=modes[0].vdisplay)continue;
    if(!modes[k].htotal||!modes[k].vtotal)continue;
    double hz=(double)modes[k].clock*1000.0/((double)modes[k].htotal*modes[k].vtotal);
    if(hz>best){best=hz;mode=modes[k];}
   }
   fprintf(stderr,"mode: %ux%u @ %.3f Hz (RX3_REFRESH=max)\n",mode.hdisplay,mode.vdisplay,best);
  }
  conn_id=conns[i];enc_id=c2.encoder_id;gotmode=1;break;
 }
 if(!gotmode){fprintf(stderr,"no connected connector\n");return 1;}
 uint32_t crtc_id=0;int crtc_idx=0;
 if(enc_id){struct drm_mode_get_encoder e={0};e.encoder_id=enc_id;if(!ioctl(fd,DRM_IOCTL_MODE_GETENCODER,&e)&&e.crtc_id)crtc_id=e.crtc_id;}
 if(!crtc_id&&res.count_crtcs)crtc_id=(uint32_t)crtcs[0];
 for(unsigned i=0;i<res.count_crtcs;i++)if((uint32_t)crtcs[i]==crtc_id){crtc_idx=i;break;}
 int W=mode.hdisplay,H=mode.vdisplay;

 struct drm_mode_get_plane_res pr={0};ioctl(fd,DRM_IOCTL_MODE_GETPLANERESOURCES,&pr);
 uint64_t planes[64];pr.plane_id_ptr=(uint64_t)planes;if(pr.count_planes>64)pr.count_planes=64;ioctl(fd,DRM_IOCTL_MODE_GETPLANERESOURCES,&pr);
 uint32_t plane_id=0;
 for(unsigned i=0;i<pr.count_planes;i++){struct drm_mode_get_plane gp={0};gp.plane_id=planes[i];if(ioctl(fd,DRM_IOCTL_MODE_GETPLANE,&gp))continue;
  if(!(gp.possible_crtcs&(1u<<crtc_idx)))continue;
  uint64_t tv=0;find_prop(fd,planes[i],DRM_MODE_OBJECT_PLANE,"type",&tv);
  if(tv==DRM_PLANE_TYPE_PRIMARY){plane_id=planes[i];break;}
  if(!plane_id)plane_id=planes[i];}
 if(!plane_id){fprintf(stderr,"no plane\n");return 1;}

 uint32_t p_crtc_mode=find_prop(fd,crtc_id,DRM_MODE_OBJECT_CRTC,"MODE_ID",0);
 uint32_t p_crtc_active=find_prop(fd,crtc_id,DRM_MODE_OBJECT_CRTC,"ACTIVE",0);
 uint32_t p_conn_crtc=find_prop(fd,conn_id,DRM_MODE_OBJECT_CONNECTOR,"CRTC_ID",0);
 uint64_t orig_fb=0;uint32_t p_fb=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"FB_ID",&orig_fb);
 uint32_t p_pcrtc=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"CRTC_ID",0);
 uint32_t p_sx=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"SRC_X",0),p_sy=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"SRC_Y",0);
 uint32_t p_sw=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"SRC_W",0),p_sh=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"SRC_H",0);
 uint32_t p_cx=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"CRTC_X",0),p_cy=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"CRTC_Y",0);
 uint32_t p_cw=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"CRTC_W",0),p_ch=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"CRTC_H",0);
 if(!(p_crtc_mode&&p_crtc_active&&p_conn_crtc&&p_fb&&p_pcrtc&&p_sw&&p_cw)){fprintf(stderr,"missing props\n");return 1;}

 /* probe: does this plane support hardware rotation (ROTATE_90)? if so we can feed a landscape buffer + let the DE rotate */
 {uint32_t rp=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"rotation",0);
  if(rp){struct drm_mode_get_property gp={0};gp.prop_id=rp;ioctl(fd,DRM_IOCTL_MODE_GETPROPERTY,&gp);
   struct drm_mode_property_enum en[32];uint32_t n=gp.count_enum_blobs>32?32:gp.count_enum_blobs;gp.enum_blob_ptr=(uint64_t)en;gp.count_enum_blobs=n;
   if(!ioctl(fd,DRM_IOCTL_MODE_GETPROPERTY,&gp)){fprintf(stderr,"ROTCAP plane %u:",plane_id);for(uint32_t i=0;i<n;i++)fprintf(stderr," %s=%llu",en[i].name,(unsigned long long)en[i].value);fprintf(stderr,"\n");}}
  else fprintf(stderr,"ROTCAP none\n");
  /* also scaling caps */
  uint32_t zp=find_prop(fd,plane_id,DRM_MODE_OBJECT_PLANE,"SCALING_FILTER",0);fprintf(stderr,"SCALING_FILTER prop=%u\n",zp);}

 uint32_t mode_blob=0;{struct drm_mode_create_blob cb={0};cb.data=(uint64_t)&mode;cb.length=sizeof(mode);if(ioctl(fd,DRM_IOCTL_MODE_CREATEPROPBLOB,&cb)){perror("blob");return 1;}mode_blob=cb.blob_id;}

 struct {uint32_t fb_id;uint32_t handle,pitch;uint64_t size;uint8_t*map;} bo[2];
 for(int b=0;b<2;b++){struct drm_mode_create_dumb cd={0};cd.width=W;cd.height=H;cd.bpp=32;
  if(ioctl(fd,DRM_IOCTL_MODE_CREATE_DUMB,&cd)){perror("create_dumb");return 1;}
  bo[b].handle=cd.handle;bo[b].pitch=cd.pitch;bo[b].size=cd.size;
  struct drm_mode_fb_cmd fbc={0};fbc.width=W;fbc.height=H;fbc.pitch=cd.pitch;fbc.bpp=32;fbc.depth=24;fbc.handle=cd.handle;
  if(ioctl(fd,DRM_IOCTL_MODE_ADDFB,&fbc)){perror("addfb");return 1;}bo[b].fb_id=fbc.fb_id;
  struct drm_mode_map_dumb md={0};md.handle=cd.handle;if(ioctl(fd,DRM_IOCTL_MODE_MAP_DUMB,&md)){perror("map");return 1;}
  bo[b].map=mmap(0,cd.size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,md.offset);if(bo[b].map==MAP_FAILED){perror("mmap dumb");return 1;}
  memset(bo[b].map,0,cd.size);}

 int rot=rotation_for(W,H);struct layout L=make_layout(W,H,rot);
 int *idx=malloc(sizeof(int)*W*H);if(!idx)return 1;
 for(int py=0;py<H;py++)for(int px=0;px<W;px++){int cx,cy;idx[py*W+px]=panel_to_canvas(&L,px,py,0,&cx,&cy)?cy*1920+cx:-1;}
 /* precompute the firmware-fb scale maps (1280x800 -> 1600x1000 nearest) to kill 1.6M integer divisions/frame */
 static int xmap[FB_W],ymap[FB_H];for(int x=0;x<FB_W;x++)xmap[x]=x*4/5;for(int y=0;y<FB_H;y++)ymap[y]=y*4/5;
 /* RX3_PLAIN=1: present an own-UI that already fills the frame -- no control chrome, scale fb0 to the WHOLE canvas */
 int plain=getenv("RX3_PLAIN")!=0;
 static int xmapP[1920],ymapP[1200];for(int x=0;x<1920;x++)xmapP[x]=x*1280/1920;for(int y=0;y<1200;y++)ymapP[y]=y*800/1200;
 fprintf(stderr,"atomic-present: %s %dx%d rot %d crtc %u(idx%d) conn %u plane %u pitch %u orig_fb %llu\n",card,W,H,rot,crtc_id,crtc_idx,conn_id,plane_id,bo[0].pitch,(unsigned long long)orig_fb);

 /* ---- G2D hardware-rotation setup (double-buffered source canvas; CPU tiled blit is the fallback) ---- */
 int g2d_ok=0,g2d_fd=-1,canvas_fd[2]={-1,-1},pan_fd[2]={-1,-1},g2d_fail=0;uint32_t canvas_pitch=0;uint8_t*canvas_map[2]={0,0};
 int g2d_rot=G2D_ROT_90;{const char*e=getenv("RX3_G2D_ROT");if(e){int r=atoi(e);g2d_rot=r==0?G2D_ROT_0:r==180?G2D_ROT_180:r==270?G2D_ROT_270:G2D_ROT_90;}}
 if(rot!=90)fprintf(stderr,"g2d: panel rot=%d (not 90) -> CPU blit only\n",rot);
 if(rot==90&&!getenv("RX3_NO_G2D")){
  g2d_fd=open("/dev/g2d",O_RDWR|O_CLOEXEC);
  if(g2d_fd<0)fprintf(stderr,"g2d: open /dev/g2d failed (%s) -> CPU blit\n",strerror(errno));
  else{
   int ok=1;
   /* two source canvases: the G2D reads frame N's canvas while the CPU composites frame N+1 into the other -- the
    * sunxi G2D is RCQ (async), so a single canvas would be overwritten mid-read (flicker). */
   for(int b=0;b<2&&ok;b++){
    struct drm_mode_create_dumb cd={0};cd.width=1920;cd.height=1200;cd.bpp=32;
    if(ioctl(fd,DRM_IOCTL_MODE_CREATE_DUMB,&cd)){fprintf(stderr,"g2d: canvas[%d] create_dumb failed -> CPU\n",b);ok=0;break;}
    canvas_pitch=cd.pitch;
    struct drm_prime_handle ph={0};ph.handle=cd.handle;ph.flags=DRM_RDWR|DRM_CLOEXEC;
    if(ioctl(fd,DRM_IOCTL_PRIME_HANDLE_TO_FD,&ph)){fprintf(stderr,"g2d: canvas[%d] prime failed -> CPU\n",b);ok=0;break;}
    canvas_fd[b]=ph.fd;canvas_map[b]=mmap(0,cd.size,PROT_READ|PROT_WRITE,MAP_SHARED,canvas_fd[b],0);
    if(canvas_map[b]==MAP_FAILED){canvas_map[b]=0;fprintf(stderr,"g2d: canvas[%d] mmap failed -> CPU\n",b);ok=0;break;}
   }
   for(int b=0;b<2&&ok;b++){struct drm_prime_handle p={0};p.handle=bo[b].handle;p.flags=DRM_CLOEXEC;
    if(ioctl(fd,DRM_IOCTL_PRIME_HANDLE_TO_FD,&p)){fprintf(stderr,"g2d: bo[%d] prime failed -> CPU\n",b);ok=0;break;}pan_fd[b]=p.fd;}
   if(ok){g2d_ok=1;fprintf(stderr,"g2d: ENABLED /dev/g2d canvas_pitch %u rot 0x%x panel_pitch %u\n",canvas_pitch,g2d_rot,bo[0].pitch);}
  }
 }
 if(!g2d_ok)fprintf(stderr,"g2d: using CPU tiled blit\n");
 /* zero-copy: when the canvas dma-buf is tightly packed (pitch==1920*4) composite straight into it (no per-frame memcpy).
  * The canvas is coherent for the G2D import, so the cache flush is off by default (RX3_G2D_SYNC=1 re-enables it). */
 int g2d_sync=0;{const char*e=getenv("RX3_G2D_SYNC");if(e)g2d_sync=atoi(e);}
 int g2d_zc=(g2d_ok&&canvas_pitch==1920u*4u);{const char*e=getenv("RX3_G2D_ZC");if(e&&!atoi(e))g2d_zc=0;}
 if(g2d_zc)frame=(uint32_t*)canvas_map[0];
 if(g2d_ok)fprintf(stderr,"g2d: zero_copy=%d sync=%d double_buffered\n",g2d_zc,g2d_sync);
 /* plain + G2D-scale: let the G2D do scale AND rotate in one BITBLT_H (HW bilinear -> no nearest-neighbor shimmer,
  * offloads the CPU upscale). Needs the 1280x800 source in a dma-buf: copy the db frame into sc each frame. */
 int sc_fd=-1; uint8_t*sc_map=0; uint32_t sc_pitch=0; int gsc=0;
 if(plain&&g2d_ok){
  struct drm_mode_create_dumb cd={0};cd.width=1280;cd.height=800;cd.bpp=32;
  if(!ioctl(fd,DRM_IOCTL_MODE_CREATE_DUMB,&cd)){
   sc_pitch=cd.pitch;struct drm_prime_handle ph={0};ph.handle=cd.handle;ph.flags=DRM_RDWR|DRM_CLOEXEC;
   if(!ioctl(fd,DRM_IOCTL_PRIME_HANDLE_TO_FD,&ph)){sc_fd=ph.fd;sc_map=mmap(0,cd.size,PROT_READ|PROT_WRITE,MAP_SHARED,sc_fd,0);if(sc_map==MAP_FAILED)sc_map=0;}
  }
  gsc=(sc_map!=0);
  fprintf(stderr,"plain: %s (sc_pitch %u)\n",gsc?"G2D scale+rotate (HW bilinear)":"CPU scale fallback",sc_pitch);
 }

 uint32_t objs[4];uint32_t cprops[4];uint32_t pids[64];uint64_t pvals[64];
 struct drm_mode_atomic at;
 int commit(uint32_t fbid,int modeset){
  int no=0,pi=0;objs[no]=plane_id;int pc=0;
  pids[pi]=p_fb;pvals[pi++]=fbid;pc++; pids[pi]=p_pcrtc;pvals[pi++]=crtc_id;pc++;
  pids[pi]=p_sx;pvals[pi++]=0;pc++;pids[pi]=p_sy;pvals[pi++]=0;pc++;
  pids[pi]=p_sw;pvals[pi++]=(uint64_t)W<<16;pc++;pids[pi]=p_sh;pvals[pi++]=(uint64_t)H<<16;pc++;
  pids[pi]=p_cx;pvals[pi++]=0;pc++;pids[pi]=p_cy;pvals[pi++]=0;pc++;
  pids[pi]=p_cw;pvals[pi++]=W;pc++;pids[pi]=p_ch;pvals[pi++]=H;pc++;
  cprops[no++]=pc;
  if(modeset){objs[no]=crtc_id;cprops[no]=0;pids[pi]=p_crtc_mode;pvals[pi++]=mode_blob;cprops[no]++;pids[pi]=p_crtc_active;pvals[pi++]=1;cprops[no]++;no++;
   objs[no]=conn_id;cprops[no]=0;pids[pi]=p_conn_crtc;pvals[pi++]=crtc_id;cprops[no]++;no++;}
  memset(&at,0,sizeof at);at.count_objs=no;at.objs_ptr=(uint64_t)objs;at.count_props_ptr=(uint64_t)cprops;at.props_ptr=(uint64_t)pids;at.prop_values_ptr=(uint64_t)pvals;
  at.flags=modeset?DRM_MODE_ATOMIC_ALLOW_MODESET:0; /* blocking commit: waits for vblank itself, no flip-event dependency (sunxi event delivery is flaky) */
  return ioctl(fd,DRM_IOCTL_MODE_ATOMIC,&at);
 }

 static const char *fonts[]={"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf","/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf","/usr/share/fonts/truetype/freefont/FreeSans.ttf",0};
 FT_Library ft;if(FT_Init_FreeType(&ft)){fprintf(stderr,"freetype init\n");return 1;}
 const char *chosen=getenv("RX3_FONT");if(!chosen||FT_New_Face(ft,chosen,0,&face)){chosen=0;for(int i=0;fonts[i];i++)if(!FT_New_Face(ft,fonts[i],0,&face)){chosen=fonts[i];break;}}
 if(!chosen){fprintf(stderr,"no font\n");return 1;}
 int sf=open(UI_STATE,O_RDWR|O_CREAT,0600);if(sf<0||ftruncate(sf,sizeof(struct ui_state)))return 1;
 struct ui_state *state=mmap(0,sizeof(*state),PROT_READ|PROT_WRITE,MAP_SHARED,sf,0);if(state==MAP_FAILED)return 1;
 if(state->magic!=0x52583333){*state=(struct ui_state){0x52583333,{1,.6,0,1,.5,.5},0,1,0,0,0,1,0};}
 box(0,0,1920,1200,plain?0x000000:0x101820);
 if(!plain)for(int i=0;i<NBUTTONS;i++)drawbutton(i,0);
 memcpy(chrome,frame,CANVAS_BYTES);

 {uint8_t*base=bo[0].map;for(int py=0;py<H;py++){const int*m=idx+py*W;uint32_t*row=(uint32_t*)(base+py*bo[0].pitch);for(int px=0;px<W;px++){int i=m[px];row[px]=i<0?0:frame[i];}}}
 if(commit(bo[0].fb_id,1)){perror("atomic modeset");return 1;}

 /* build fbdev-restore commit (plane FB_ID=orig_fb, full modeset) for the signal handler */
 if(orig_fb){int no=0,pi=0;g_robjs[no]=plane_id;int pc=0;
  g_rpids[pi]=p_fb;g_rpvals[pi++]=orig_fb;pc++;g_rpids[pi]=p_pcrtc;g_rpvals[pi++]=crtc_id;pc++;
  g_rpids[pi]=p_sx;g_rpvals[pi++]=0;pc++;g_rpids[pi]=p_sy;g_rpvals[pi++]=0;pc++;
  g_rpids[pi]=p_sw;g_rpvals[pi++]=(uint64_t)W<<16;pc++;g_rpids[pi]=p_sh;g_rpvals[pi++]=(uint64_t)H<<16;pc++;
  g_rpids[pi]=p_cx;g_rpvals[pi++]=0;pc++;g_rpids[pi]=p_cy;g_rpvals[pi++]=0;pc++;
  g_rpids[pi]=p_cw;g_rpvals[pi++]=W;pc++;g_rpids[pi]=p_ch;g_rpvals[pi++]=H;pc++;
  g_rcprops[no++]=pc;
  g_robjs[no]=crtc_id;g_rcprops[no]=0;g_rpids[pi]=p_crtc_mode;g_rpvals[pi++]=mode_blob;g_rcprops[no]++;g_rpids[pi]=p_crtc_active;g_rpvals[pi++]=1;g_rcprops[no]++;no++;
  g_robjs[no]=conn_id;g_rcprops[no]=0;g_rpids[pi]=p_conn_crtc;g_rpvals[pi++]=crtc_id;g_rcprops[no]++;no++;
  memset(&g_rat,0,sizeof g_rat);g_rat.count_objs=no;g_rat.objs_ptr=(uint64_t)g_robjs;g_rat.count_props_ptr=(uint64_t)g_rcprops;g_rat.props_ptr=(uint64_t)g_rpids;g_rat.prop_values_ptr=(uint64_t)g_rpvals;g_rat.flags=DRM_MODE_ATOMIC_ALLOW_MODESET;
  g_fd=fd;g_have_restore=1;}
 signal(SIGTERM,onterm);signal(SIGINT,onterm);signal(SIGSEGV,onterm);signal(SIGBUS,onterm);signal(SIGABRT,onterm);signal(SIGFPE,onterm);signal(SIGUSR1,ondump);

 long long t_last=0;{struct timespec tp;clock_gettime(CLOCK_MONOTONIC,&tp);t_last=(long long)tp.tv_sec*1000+tp.tv_nsec/1000000;}
 int fcount=0,content=0,wavecount=0,chromecount=0,gateskip=0;unsigned wave_sh=~0u;long long t_comp=0,t_rend=0;int back=0,failn=0;
 /* per-section render accounting (RX3_PROF=1): the composite writes ~9.2MB/frame into a
  * write-combine canvas, so we need to know which part actually costs the time before cutting. */
 int prof=getenv("RX3_PROF")!=0;long long t_chr=0,t_ctr=0,t_rc=0,t_wid=0,_p0=0,_p1=0,t_cmt=0,t_hash=0;
 #define USNOW() ({struct timespec _t;clock_gettime(CLOCK_MONOTONIC,&_t);(long long)_t.tv_sec*1000000+_t.tv_nsec/1000;})  /* render-ahead: bo[0] is already rendered by the modeset commit above, so commit it first */
 static struct cue_ov OV,OV2; cue_overlay_init(&OV,"");   /* deck1 Cueline overlay (no-op until rx3-wave-reader publishes) */
 cue_overlay_init(&OV2,"2");  /* deck2 overlay: active only if RX3_WAVE_SHM2 + RX3_WAVE_RECT2 set */
 unsigned panel_sh[2]={~0u,~0u},panel_ch[2]={~0u,~0u},panel_vh[2]={~0u,~0u};  /* what each panel buffer holds */
 long long chrome_us=0;   /* last chrome refresh, for the VU rate limit */
 int g_recolor=getenv("RX3_RECOLOR")!=0;  /* 1 = recolor the firmware's own rendered wave (no readers/OCR) */
 fprintf(stderr,"loop start\n");
 for(;;){
  struct timespec ca;clock_gettime(CLOCK_MONOTONIC,&ca);
  int nb=back^1;  /* render-ahead: prepare the OTHER buffer now; commit the already-rendered current one below, so the
                   * async G2D into bo[nb] overlaps the blocking commit's vblank wait instead of serializing after it */
  if(g2d_zc)frame=(uint32_t*)canvas_map[nb];
  if(db_base)s=(uint32_t*)(db_base+DB_HDR+(size_t)(*db_idx&1)*DB_FBSZ);  /* composite from the stable buffer */
  /* Per-buffer change detection, BEFORE the composite so unchanged pixels cost nothing. It used
   * to run after, which meant a completely static screen (browse, menus, an idle deck) still paid
   * the full ~9.2MB of canvas writes plus the G2D rotate to produce an identical image.
   *
   * Three signatures, because the screen has three parts that change at very different rates and
   * the panel can be refreshed piecewise: the G2D was measured to rotate src clip_rect into
   * dst clip_rect without touching a pixel outside it, so the centre can be re-rotated on its own
   * (src FB_X,FB_Y FB_WxFB_H -> dst CANVAS_H-(FB_Y+FB_H),FB_X FB_HxFB_W) while the chrome already on the panel
   * stay as they are. Those rects are measured, not derived -- see g2d-rotmap-probe.c; the
   * hardware does NOT preserve absolute position, it maps src_clip onto dst_clip.
   *   sh = the firmware's framebuffer  -> the centre
   *   ch = cursor / buttons / HP CUE   -> the chrome, ungated (input must never lag)
   *   vh = the six VU levels           -> the chrome, rate-limited
   * Splitting vh out of ch is the point of the whole exercise: the VU levels jitter with the audio,
   * so folding them in ungated marks every single frame dirty while a track plays and saves
   * nothing. A level meter reads identically at 20Hz, whereas the waveform scroll is what the eye
   * actually tracks -- so gating the VU is what buys the scroll its frame budget.
   *
   * The hashes are tracked PER PANEL BUFFER: the loop composites into bo[nb] while committing
   * bo[back], so what bo[nb] already holds is from two frames ago. Comparing against a single
   * global "last" value would re-use a stale buffer. */
  if(prof)_p0=USNOW();
  unsigned sh=2166136261u;for(int p=0;p<1280*800;p+=397){sh=(sh^s[p])*16777619u;}
  /* How often does the FIRMWARE actually redraw its waveform? The present rate says nothing about
   * that: we can present 58 times a second and still show the same picture twice if the player
   * only draws it 34 times, which looks exactly like dropped frames even though none are dropped.
   * Hash only the deck-1 wave band, in fb coordinates, so this counts the PLAYER's redraws. */
  {unsigned wh=2166136261u;
   int fx0=(OV.rx-FB_X)*4/5,fy0=(OV.ry-FB_Y)*4/5,fw=OV.rw*4/5,fh=OV.rh*4/5;
   if(fx0<0)fx0=0; if(fy0<0)fy0=0;
   if(fx0+fw>1280)fw=1280-fx0; if(fy0+fh>800)fh=800-fy0;
   for(int y=0;y<fh;y+=4){const uint32_t*r=s+(size_t)(fy0+y)*1280+fx0;
    for(int x=0;x<fw;x+=7)wh=(wh^r[x])*16777619u;}
   if(wh!=wave_sh){wave_sh=wh;wavecount++;}}
  unsigned ch=2166136261u;
  ch=(ch^(unsigned)state->pressed)*16777619u;
  ch=(ch^(unsigned)state->headphone_cue)*16777619u;
  ch=(ch^(unsigned)(state->cursor_visible?state->cursor_x*1921+state->cursor_y+1:0))*16777619u;
  /* Nothing on the chrome is driven by the audio any more (the VU meters went with the side
   * faders), so there is no longer a fast-changing component to rate-limit: vh now only tracks
   * the crossfader toggle, and the chrome is static in practice. That is what lets the centre-only
   * blit apply to essentially every frame. */
  long long now_us=USNOW();
  refresh_btnstate(state,now_us);
  unsigned vh=(2166136261u^btnstate)*16777619u;
  int need_center=(panel_sh[nb]!=sh);
  int need_chrome=(panel_ch[nb]!=ch)||((panel_vh[nb]!=vh)&&now_us-chrome_us>=25000);
  /* these paths rewrite the whole canvas, so they can only ever do a full blit */
  if(gsc||plain||!g2d_ok)need_chrome=need_center=1;
  int skip=(!need_center&&!need_chrome);
  if(need_center)content++;
  if(need_chrome)chromecount++;   /* these are the expensive frames: full-canvas blit, not centre-only */
  if(prof)t_hash+=USNOW()-_p0;
  if(!skip){
  if(gsc){ for(int y=0;y<800;y++)memcpy(sc_map+(size_t)y*sc_pitch,s+(size_t)y*1280,1280*4); }  /* source into the G2D scale buffer */
  else if(plain){ for(int y=0;y<1200;y++){const uint32_t*sr=s+ymapP[y]*1280;uint32_t*fr=frame+y*1920;for(int x=0;x<1920;x++)fr[x]=sr[xmapP[x]];} }
  else {
  /* restore only the chrome OUTSIDE the firmware-fb rect: the top strip, the two side columns and the bottom strip.
   * The scale-copy below rewrites the whole centre every frame, so memcpy'ing it from chrome is wasted bandwidth
   * (~6MB/frame) -- skipping it is the difference between ~38 and ~60fps on the write-combine canvas. */
  if(prof)_p0=USNOW();
  if(need_chrome){
   memcpy(frame,chrome,(size_t)FB_Y*CANVAS_W*4);                                  /* top strip */
   for(int y=FB_Y;y<BOT_TOP;y++){uint32_t*fr=frame+y*CANVAS_W;const uint32_t*cr=chrome+y*CANVAS_W;
    memcpy(fr,cr,SIDE_W*4);memcpy(fr+FB_X+FB_W,cr+FB_X+FB_W,(CANVAS_W-FB_X-FB_W)*4);}   /* side strips */
   memcpy(frame+(size_t)BOT_TOP*CANVAS_W,chrome+(size_t)BOT_TOP*CANVAS_W,(size_t)BOT_H*CANVAS_W*4);
  }
  if(prof){_p1=USNOW();t_chr+=_p1-_p0;_p0=_p1;}
  if(need_center)for(int y=0;y<FB_H;y++){const uint32_t*sr=s+ymap[y]*1280;uint32_t*fr=frame+(size_t)(y+FB_Y)*CANVAS_W+FB_X;for(int x=0;x<FB_W;x++)fr[x]=sr[xmap[x]];}
  if(prof){_p1=USNOW();t_ctr+=_p1-_p0;_p0=_p1;}
  if(!need_center){} else if(g_recolor){ if(cue_overlay_recolor(&OV,s,frame,1920,1200)==0)gateskip++; /* gate refused: this frame shows the firmware's RAW palette, not ours */ cue_overlay_recolor(&OV2,s,frame,1920,1200); } /* recolor firmware's own wave (perfect sync) */
  else { cue_overlay_draw(&OV,frame,1920,1200);  /* deck1: spectral from rekordbox+OCR (region = RX3_WAVE_RECT) */
         cue_overlay_draw(&OV2,frame,1920,1200); } /* deck2: (region = RX3_WAVE_RECT2, shm = RX3_WAVE_SHM2) */
  if(prof){_p1=USNOW();t_rc+=_p1-_p0;_p0=_p1;}
  /* The chrome buffer is prerendered once, so anything that CHANGES has to be drawn over the
   * restored copy: the pressed highlight, and every button whose colour tracks a state (the
   * prerender ran before the first state read, so those are stale in the buffer by definition).
   * Ten buttons, only on frames that restore the chrome -- it does not show up in the profile. */
  if(need_chrome)for(int i=0;i<NBUTTONS;i++){
   int dn=(state->pressed&(1u<<i))!=0;
   if(dn||buttons[i].st!=ST_NONE)drawbutton(i,dn);
  }
  if(state->cursor_visible){int cx=state->cursor_x,cy=state->cursor_y;for(int y=0;y<22;y++)for(int x=0;x<=y&&x<16;x++){int px=cx+x,py=cy+y;if(px<0||px>=1920||py<0||py>=1200)continue;int edge=(x==0||x==y||y==21||x==15);frame[py*1920+px]=edge?0x000000:0xffffff;}}
  if(prof)t_wid+=USNOW()-_p0;
  }
  }  /* end !skip */
  struct timespec cm;clock_gettime(CLOCK_MONOTONIC,&cm);
  if(!skip&&g2d_ok){
   g2d_blt_h_t blt;memset(&blt,0,sizeof blt);blt.flag_h=g2d_rot;
   if(gsc){
    /* G2D does scale (1280x800 -> panel, 1.5x) AND rotate in one op: HW bilinear -> no CPU-upscale shimmer */
    if(g2d_sync){struct dma_buf_sync_t sy;sy.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_WRITE;ioctl(sc_fd,DMA_BUF_IOCTL_SYNC,&sy);}
    blt.src_image_h.fd=sc_fd;blt.src_image_h.width=sc_pitch/4;blt.src_image_h.height=800;
    blt.src_image_h.clip_rect.w=1280;blt.src_image_h.clip_rect.h=800;
   }else{
    /* zero-copy (frame==canvas_map) when packed, else copy the static canvas into the dma-buf; flush CPU writes
     * (unless RX3_G2D_SYNC=0), then hardware-rotate into bo[nb] */
    if(!g2d_zc)for(int y=0;y<1200;y++)memcpy(canvas_map[nb]+(size_t)y*canvas_pitch,frame+y*1920,1920*4);
    if(g2d_sync){struct dma_buf_sync_t sy;sy.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_WRITE;ioctl(canvas_fd[nb],DMA_BUF_IOCTL_SYNC,&sy);}
    blt.src_image_h.fd=canvas_fd[nb];blt.src_image_h.width=canvas_pitch/4;blt.src_image_h.height=1200;
    if(need_chrome){blt.src_image_h.clip_rect.w=1920;blt.src_image_h.clip_rect.h=1200;}
    else{/* centre-only: the chrome already on the panel is still valid, so rotate just the region
          * the scale-copy rewrote. Measured at 5.68ms against 8.22ms for the full canvas. */
     blt.src_image_h.clip_rect.x=FB_X;blt.src_image_h.clip_rect.y=FB_Y;
     blt.src_image_h.clip_rect.w=FB_W;blt.src_image_h.clip_rect.h=FB_H;}
   }
   blt.src_image_h.format=G2D_FORMAT_XRGB8888;blt.src_image_h.use_phy_addr=0;
   blt.src_image_h.alpha=255;blt.src_image_h.mode=G2D_GLOBAL_ALPHA;blt.src_image_h.gamut=G2D_BT709;
   blt.dst_image_h.format=G2D_FORMAT_XRGB8888;blt.dst_image_h.fd=pan_fd[nb];blt.dst_image_h.use_phy_addr=0;
   blt.dst_image_h.width=bo[nb].pitch/4;blt.dst_image_h.height=H;
   if(need_chrome||gsc){blt.dst_image_h.clip_rect.w=W;blt.dst_image_h.clip_rect.h=H;}
   else{blt.dst_image_h.clip_rect.x=CANVAS_H-(FB_Y+FB_H);blt.dst_image_h.clip_rect.y=FB_X;
        blt.dst_image_h.clip_rect.w=FB_H;blt.dst_image_h.clip_rect.h=FB_W;}
   blt.dst_image_h.alpha=255;blt.dst_image_h.mode=G2D_GLOBAL_ALPHA;blt.dst_image_h.gamut=G2D_BT709;
   if(ioctl(g2d_fd,G2D_CMD_BITBLT_H,&blt)){if(++g2d_fail>=3){fprintf(stderr,"g2d: BITBLT_H failed (%s) -> CPU fallback\n",strerror(errno));g2d_ok=0;}}
   else g2d_fail=0;
  }
  if(!skip){                      /* bo[nb] now carries these; a later frame compares against them */
   panel_sh[nb]=sh;
   if(need_chrome){panel_ch[nb]=ch;panel_vh[nb]=vh;chrome_us=now_us;}
  }
  if(!g2d_ok){
   uint8_t*base=bo[nb].map;uint32_t pitch=bo[nb].pitch;
   /* tiled blit: the 90deg rotation reads frame[] with a large stride; processing WxH in 64x64 tiles keeps
    * each tile's source canvas block (~64x64) in L1/L2, cutting cache misses ~that was the 30ms hog. */
   {int T=64;for(int pyt=0;pyt<H;pyt+=T){int pye=pyt+T<H?pyt+T:H;for(int pxt=0;pxt<W;pxt+=T){int pxe=pxt+T<W?pxt+T:W;
    for(int py=pyt;py<pye;py++){const int*m=idx+py*W;uint32_t*row=(uint32_t*)(base+py*pitch);
     for(int px=pxt;px<pxe;px++){int i=m[px];row[px]=i<0?0:frame[i];}}}}}
  }
  struct timespec cb;clock_gettime(CLOCK_MONOTONIC,&cb);
  t_rend+=((long long)cm.tv_sec*1000000+cm.tv_nsec/1000)-((long long)ca.tv_sec*1000000+ca.tv_nsec/1000);
  t_comp+=((long long)cb.tv_sec*1000000+cb.tv_nsec/1000)-((long long)cm.tv_sec*1000000+cm.tv_nsec/1000);
  if(prof)_p0=USNOW();
  int cr=commit(bo[back].fb_id,0);
  if(cr){if(errno==EINVAL)cr=commit(bo[back].fb_id,1);}
  if(prof)t_cmt+=USNOW()-_p0;
  if(cr){/* commit failing (e.g. not DRM master = a duplicate instance): back off, never busy-spin; bail so the
            watchdog/other presenter takes over instead of saturating the CPU and starving sshd. */
   if(++failn>=60){fprintf(stderr,"atomic-present: %d consecutive commit fails, exiting for fallback\n",failn);onterm(0);}
   usleep(16666);}
  else failn=0; /* blocking commit already waited for vblank -> paced, no poll/event needed */
  if(g_dump){g_dump=0;int df=open("/tmp/panel-dump.raw",O_WRONLY|O_CREAT|O_TRUNC,0644);
   if(df>=0){for(int y=0;y<H;y++){ssize_t ww=write(df,bo[back].map+(size_t)y*bo[back].pitch,(size_t)W*4);(void)ww;}close(df);
    fprintf(stderr,"panel dump %dx%d pitch %u -> /tmp/panel-dump.raw\n",W,H,bo[back].pitch);}
   /* canvas (pre-rotation) that produced this scanout = canvas_map[back] (G2D source for bo[back]) */
   if(g2d_ok&&canvas_map[back]){int cf=open("/tmp/canvas-dump.raw",O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(cf>=0){for(int y=0;y<1200;y++){ssize_t ww=write(cf,canvas_map[back]+(size_t)y*canvas_pitch,(size_t)1920*4);(void)ww;}close(cf);
     fprintf(stderr,"canvas dump 1920x1200 -> /tmp/canvas-dump.raw\n");}}}
  back^=1;
  if(++fcount>=120){long long now=(long long)cb.tv_sec*1000+cb.tv_nsec/1000000;fprintf(stderr,"atomic-present: %.1f fps present, %.1f content, %.1f wave, %.1f chrome, %.1f gateskip, render %.1f ms, blit %.1f ms\n",120000.0/(now-t_last),content*1000.0/(now-t_last),wavecount*1000.0/(now-t_last),chromecount*1000.0/(now-t_last),gateskip*1000.0/(now-t_last),t_rend/120000.0,t_comp/120000.0);
   if(prof)fprintf(stderr,"  prof: chrome %.2f, center %.2f, recolor %.2f, widgets %.2f, hash %.2f, commit %.2f ms\n",t_chr/120000.0,t_ctr/120000.0,t_rc/120000.0,t_wid/120000.0,t_hash/120000.0,t_cmt/120000.0);
   t_last=now;fcount=0;content=0;wavecount=0;chromecount=0;gateskip=0;t_comp=0;t_rend=0;t_chr=0;t_ctr=0;t_rc=0;t_wid=0;t_cmt=0;t_hash=0;}
 }
}
