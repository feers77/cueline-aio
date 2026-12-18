/* RX3 v1.20 input adapter: use the firmware's message-queued key entry. */
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <string.h>
extern int close(int);
static void fpscount_log(void);   /* defined below; led thread calls it */
/* Vinyl (jog) mode as the firmware itself holds it: UiGetPlayModeVinyl(deck) @0xfd3fc, which is
   two null checks and a byte read (ui::StatWatcher::getPlayModeVinyl: player+0x2d bit 0), so it is
   safe from any thread and returns 0 until the UI exists. Published to ui_state.vinyl_on (offset
   52) whenever it changes -- including when it is changed from the UTILITY menu rather than by our
   key -- so the touch button and the FLX6 light can never disagree with the machine. */
static int vinyl_get(int deck){return ((int(*)(int))0xfd3fc)(deck)&1;}
static void vinyl_publish(void){
 static unsigned last=~0u;
 unsigned v=(unsigned)vinyl_get(0)|(unsigned)vinyl_get(1)<<1;
 if(v==last)return;
 int fd=open("/dev/rx3-ui-state",O_RDWR);
 if(fd<0)return;
 if(pwrite(fd,&v,4,52)==4)last=v;
 close(fd);
}
extern char *program_invocation_short_name;
extern int pthread_create(unsigned long*,const void*,void *(*)(void*),void*);
struct command {int key,operation,channel,value;float analog;int extra;};
/* State query (key 0xFFFF on the control FIFO): dump engine state via the firmware's own DjEngineIF getters to /tmp/rx3-query.txt. */
static char *putnum(char *p,long v){char t[16];int n=0;if(v<0){*p++='-';v=-v;}do{t[n++]='0'+v%10;v/=10;}while(v);while(n)*p++=t[--n];return p;}
static char *putf(char *p,float f){long m=(long)(f*1000+(f<0?-0.5f:0.5f));p=putnum(p,m/1000);*p++='.';long r=m<0?-m%1000:m%1000;*p++='0'+r/100;*p++='0'+(r/10)%10;*p++='0'+r%10;return p;}
static void query_state(void){
 int (*route)(void*,int)=(void*)0x50708,(*xfa)(void*,int)=(void*)0x4ccc4,(*cfxt)(void*,int)=(void*)0x4e37c,(*playing)(void*,int)=(void*)0x45984,(*realmix)(void*)=(void*)0x4e7f8;
 float (*fader)(void*,int)=(void*)0x4c744,(*trim)(void*,int)=(void*)0x4c51c,(*cfxc)(void*,int)=(void*)0x4e4e4,(*tempo)(void*,int)=(void*)0x45f24;
 void *eng=*(void **)0x011492d8;if(!eng)return;   /* DjEngineIF singleton (same one allinone_debug::mixeron uses) */
 char buf[1024],*p=buf;
 for(int i=0;i<2;i++){const char *l="input";while(*l)*p++=*l++;*p++='0'+i;const char *k=" route=";while(*k)*p++=*k++;p=putnum(p,route(eng,i));k=" xfassign=";while(*k)*p++=*k++;p=putnum(p,xfa(eng,i));k=" fader=";while(*k)*p++=*k++;p=putf(p,fader(eng,i));k=" trim=";while(*k)*p++=*k++;p=putf(p,trim(eng,i));k=" cfxtype=";while(*k)*p++=*k++;p=putnum(p,cfxt(eng,i));k=" cfxcolor=";while(*k)*p++=*k++;p=putf(p,cfxc(eng,i));*p++='\n';}
 for(int i=0;i<2;i++){const char *l="player";while(*l)*p++=*l++;*p++='0'+i;const char *k=" playing=";while(*k)*p++=*k++;p=putnum(p,playing(eng,i));k=" tempo=";while(*k)*p++=*k++;p=putf(p,tempo(eng,i));*p++='\n';}
 const char *k="realmixer=";while(*k)*p++=*k++;p=putnum(p,realmix(eng));*p++='\n';
 /* Loops: looping, loop in/out adjust mode, and the adjust time in ms (the length of the loop being adjusted). */
 {int (*looping)(void*,int)=(void*)0x482e4,(*outadj)(void*,int)=(void*)0x493c8,(*inadj)(void*,int)=(void*)0x49318;
  long (*adjtime)(void*,int)=(void*)0x49528;
  for(int i=0;i<2;i++){
   const char *l="loop";while(*l)*p++=*l++;*p++='0'+i;
   l=" looping=";while(*l)*p++=*l++;p=putnum(p,looping(eng,i)&255);
   l=" inadj=";while(*l)*p++=*l++;p=putnum(p,inadj(eng,i)&255);
   l=" outadj=";while(*l)*p++=*l++;p=putnum(p,outadj(eng,i)&255);
   l=" adjtime=";while(*l)*p++=*l++;p=putnum(p,adjtime(eng,i));*p++='\n';}}
 int fd=open("/tmp/rx3-query.txt",01|0100|01000,0644);if(fd>=0){write(fd,buf,p-buf);close(fd);}
}
/* ---- Panel LEDs ----
   On the real unit the firmware drives its button lights through panel microcontrollers on SPI; here nothing answers,
   so it never sends them. The state is still computed: every 20 ms ui::PanelComController::timerCallback (UiMain)
   rebuilds the uif::LedStat held at LedManager+48. Find that LedManager once (through the PanelComController, by its
   vtable) and publish the LEDs to /tmp/rx3-leds for the controller bridge.
   LedStat: +4 u16 used, +8 Led[44 bytes], +12 u16 ids, +14 u16 per-id slots (one per deck), +16 u16 index[id*slots+deck-1]
   (0 = unlit, else 1-based Led). Led: +16 state (1 lit, 2 blinking), +20 brightness (0 full, 1 dim), +28 blink period
   in ms, +40..42 RGB. Published per id and deck, 8 bytes: present, state, brightness, r, g, b, period lo, hi.
   After the table: the two mixer channels' levels as int32 (djengine::DjEngineIF::getInputChLevelMono, the value
   ui::Mixer::MonoLvMeter turns into the RX3's channel meter), for the controller's VU meters. */
extern int sscanf(const char*,const char*,...);
#define VT_PANELCOM (0x4cfb08+8)
#define VT_LEDMGR (0x4d5e60+8)
static struct {unsigned lo,hi,rwp;} regions[1024];static int nregions,scanned,hits;
static int readable(unsigned a,unsigned len){for(int i=0;i<nregions;i++)if(a>=regions[i].lo&&a+len<=regions[i].hi)return 1;return 0;}
static int plausible_mgr(unsigned m){
 if(m&3||!readable(m,128)||*(const unsigned*)m!=VT_LEDMGR)return 0;const unsigned char *st=(const unsigned char*)m+48;
 unsigned ids=*(const unsigned short*)(st+12),slots=*(const unsigned short*)(st+14),leds=*(const unsigned*)(st+8),idx=*(const unsigned*)(st+16);
 return ids>0&&ids<=256&&slots>=1&&slots<=4&&readable(leds,44)&&readable(idx,ids*slots*2);}
/* Readable mappings from /hostproc/self/maps; the PanelComController lives on the heap and holds its LedManager at +88. */
static const unsigned char *find_led_manager(void){
 static char buf[131072];int fd=open("/hostproc/self/maps",O_RDONLY);if(fd<0)return 0;   /* the chroot's /proc is the firmware's fake one; mount-rx3.sh mounts a real one here */
 int n=0,r;while(n<(int)sizeof(buf)-1&&(r=read(fd,buf+n,sizeof(buf)-1-n))>0)n+=r;close(fd);buf[n]=0;
 nregions=0;
 for(char *line=buf;*line&&nregions<1024;){unsigned lo,hi;char perm[5];
  if(sscanf(line,"%x-%x %4s",&lo,&hi,perm)==3&&perm[0]=='r'){regions[nregions].lo=lo;regions[nregions].hi=hi;regions[nregions].rwp=perm[1]=='w'&&perm[3]=='p';nregions++;}
  char *nl=strchr(line,'\n');if(!nl)break;line=nl+1;}
 scanned=hits=0;
 for(int i=0;i<nregions;i++){if(!regions[i].rwp||regions[i].hi-regions[i].lo>(256u<<20))continue;scanned++;
  for(const unsigned *w=(const unsigned*)regions[i].lo;w<(const unsigned*)regions[i].hi;w++)
   if(*w==VT_PANELCOM&&readable((unsigned)w,92)){unsigned m=w[22];hits++;if(plausible_mgr(m))return (const unsigned char*)m;}}
 return 0;
}
#define LED_IDS 64
static void snapshot_leds(const unsigned char *mgr,unsigned char *out){
 const unsigned char *st=mgr+48;unsigned ids=*(const unsigned short*)(st+12),slots=*(const unsigned short*)(st+14);
 const unsigned char *leds=*(const unsigned char*const*)(st+8);const unsigned short *idx=*(const unsigned short*const*)(st+16);
 for(unsigned id=0;id<LED_IDS;id++)for(unsigned d=0;d<2;d++){unsigned char *o=out+16+(id*2+d)*8;
  unsigned e=id<ids&&d<slots?idx[id*slots+d]:0;
  if(!e){for(int k=0;k<8;k++)o[k]=0;continue;}
  const unsigned char *L=leds+44*(e-1);unsigned per=*(const unsigned*)(L+28);
  o[0]=1;o[1]=L[16];o[2]=L[20];o[3]=L[40];o[4]=L[41];o[5]=L[42];o[6]=per&255;o[7]=(per>>8)&255;}
}
static void put_levels(unsigned char *o){
 long (*level)(void*,int)=(void*)0x50170;   /* DjEngineIF::getInputChLevelMono(EnMixerInput); uses the global engine */
 if(!*(void *volatile *)0x011493c0){for(int k=0;k<8;k++)o[k]=0;return;}
 for(int ch=0;ch<2;ch++){long v=level(0,ch);for(int k=0;k<4;k++)o[ch*4+k]=(unsigned long)v>>(8*k);}
}
/* The firmware's audio thread writes its outputs continuously. Once (2026-10-02) it was found spinning in a SIGSEGV
   loop in playengine::BeatSync::checkPrecision (null+0x24), its handler returning to the faulting instruction, and
   all audio stopped for good; the trigger is unknown. Say so in the player log when the writes stop. */
extern long long rx3_last_audio_write;extern long long rx3_now_us(void);
static void watch_audio(void){
 static int stalled;long long last=rx3_last_audio_write;if(!last)return;
 int now_stalled=rx3_now_us()-last>3000000;
 if(now_stalled&&!stalled){const char m[]="RX3 audio: the firmware's audio thread has stopped writing for 3 s (crash loop?); restart the player\n";write(2,m,sizeof(m)-1);}
 if(!now_stalled&&stalled){const char m[]="RX3 audio: the firmware's audio thread is writing again\n";write(2,m,sizeof(m)-1);}
 stalled=now_stalled;
}
static void *led_thread(void *unused){
 const unsigned char *mgr=0;
 for(int tries=0;!mgr;tries++){sleep(2);mgr=find_led_manager();if(tries==30&&!mgr){char m[96];int k=0;const char *t="RX3 LEDs: LedManager not found (maps ";while(*t)m[k++]=*t++;
   unsigned v[3]={nregions,scanned,hits};for(int j=0;j<3;j++){char d[12];int q=0;unsigned x=v[j];do{d[q++]='0'+x%10;x/=10;}while(x);while(q)m[k++]=d[--q];m[k++]=j<2?'/':')';}
   m[k++]='\n';write(2,m,k);return 0;}}
 const char m[]="RX3 LEDs: publishing the panel LEDs to /tmp/rx3-leds\n";write(2,m,sizeof(m)-1);
 int fd=open("/tmp/rx3-leds",O_WRONLY|O_CREAT|O_TRUNC,0644);if(fd<0)return 0;
 static unsigned char a[16+LED_IDS*2*8+8],b[sizeof(a)],last[sizeof(a)];unsigned seq=0;
 a[0]='R';a[1]='X';a[2]='L';a[3]='1';a[8]=LED_IDS;
 for(;;){
  usleep(20000);watch_audio();fpscount_log();vinyl_publish();
  /* The firmware clears and refills the table every 20 ms; publish only a state seen twice in a row. */
  snapshot_leds(mgr,a+0);usleep(1500);for(int k=0;k<16;k++)b[k]=a[k];snapshot_leds(mgr,b);
  if(memcmp(a+16,b+16,LED_IDS*2*8))continue;
  put_levels(a+16+LED_IDS*2*8);
  if(!memcmp(a+16,last+16,sizeof(a)-16))continue;
  seq++;a[4]=seq;a[5]=seq>>8;a[6]=seq>>16;a[7]=seq>>24;pwrite(fd,a,sizeof(a),0);for(unsigned k=0;k<sizeof(a);k++)last[k]=a[k];
 }
 return 0;
}
/* ---- fpsboost step 1: count DirectFB fills/blits (Cueline lesson) ------------------------------
   Cueline's fpsboost skips redundant synchronous DMA background fills (parent+child widget clear
   the same rect with the same colour): -49% fill bytes/frame, 2.8-8.2ms/frame saved, proven identical
   by write-watch. RX3 has DirectFB statically linked with symbols: DS_HW_Core_Surface_FillRectangle
   @0x1a46dc, Blit @0x1a4590. Step 1 = count calls/bytes per second via runtime trampolines (first two
   prologue instructions copied, no PC-relative ones), gated by /run/rx3-fpscount. Reversible: the
   patch lives in process memory only; restarting the player restores stock. */
static unsigned long fc_fills, fc_bytes, fc_blits;
static void fill_count_c(unsigned *a){ fc_fills++; fc_bytes += (unsigned long)a[2]*a[3]*4; }
static void blit_count_c(void){ fc_blits++; }
__attribute__((naked)) static void fill_hook(void){
 __asm volatile(
  "stmfd sp!, {r0-r4, lr}\n"
  "add r0, sp, #4\n"
  "bl fill_count_c\n"
  "ldmfd sp!, {r0-r4, lr}\n"
  ".word 0xe92d4030\n"   /* push {r4,r5,lr} */
  ".word 0xe24dd014\n"   /* sub sp, sp, #0x14 */
  "ldr pc, [pc, #-4]\n"
  ".word 0x001a2464\n");
}
__attribute__((naked)) static void blit_hook(void){
 __asm volatile(
  "stmfd sp!, {r0-r3, lr}\n"
  "bl blit_count_c\n"
  "ldmfd sp!, {r0-r3, lr}\n"
  ".word 0xe92d4030\n"   /* push {r4,r5,lr} */
  ".word 0xe1a04000\n"   /* mov r4, r0 */
  "ldr pc, [pc, #-4]\n"
  ".word 0x001a85fc\n");
}
/* g2d_blit is an UNDEFINED symbol in rbp-pi (resolved from the chroot's g2d lib) => interposable.
   The RX3's wave surface copy goes through it (the Cueline DMA-copy analog). Count calls; forward
   all registers and stack args untouched to the real one via RTLD_NEXT. */
static unsigned long fc_g2d;
static void *real_g2d_blit;
static void g2d_count_c(void){ fc_g2d++; }
__attribute__((naked)) void g2d_blit(void){
 __asm volatile(
  "stmfd sp!, {r0-r3, ip, lr}\n"
  "bl g2d_count_c\n"
  "ldmfd sp!, {r0-r3, ip, lr}\n"
  "ldr ip, =real_g2d_blit\n"
  "ldr ip, [ip]\n"
  "bx ip\n");
}
static void fpscount_install(void){
 int fd=open("/tmp/rx3-fpscount",O_RDONLY); if(fd<0)return; close(fd);
 extern int mprotect(void*,unsigned,int);
 unsigned char *f=(unsigned char*)0x1a245c, *b=(unsigned char*)0x1a85f4;  /* DS_GR_FillRect, software fill core (via DS_MIF_FillRect) */
 mprotect((void*)((unsigned)f&~0xfff),0x2000,7);
 *(unsigned*)f=0xe51ff004; *(unsigned*)(f+4)=(unsigned)fill_hook;
 *(unsigned*)b=0xe51ff004; *(unsigned*)(b+4)=(unsigned)blit_hook;
 __builtin___clear_cache((char*)f,(char*)f+8); __builtin___clear_cache((char*)b,(char*)b+8);
 if(!real_g2d_blit){ extern void *dlsym(void*,const char*); real_g2d_blit=dlsym((void*)-1,"g2d_blit"); }
 const char m[]="RX3 fpscount: hooks installed\n"; write(2,m,sizeof(m)-1);
}
static void fpscount_log(void){
 static unsigned long long last; static unsigned long pf, pb, pl, pg;
 unsigned long long now=rx3_now_us();
 if(last && now-last>=2000000){
  char line[160],*p=line;
  const char *t="fpscount fills/s=";while(*t)*p++=*t++;p=putnum(p,(fc_fills-pf)/2);
  const char *u=" KB/s=";while(*u)*p++=*u++;p=putnum(p,(fc_bytes-pb)/2048);
  const char *v=" blits/s=";while(*v)*p++=*v++;p=putnum(p,(fc_blits-pl)/2);
  const char *w=" g2d/s=";while(*w)*p++=*w++;p=putnum(p,(fc_g2d-pg)/2);
  *p++='\n';write(2,line,p-line);
  int fd=open("/tmp/rx3-fpscount.txt",O_WRONLY|O_CREAT|O_APPEND,0644);if(fd>=0){write(fd,line,p-line);close(fd);}
  pf=fc_fills;pb=fc_bytes;pl=fc_blits;pg=fc_g2d;last=now;
 } else if(!last) last=now;
}
/* ---- Fase B: decks 3 and 4 inside the two-deck firmware --------------------------------------
   How the audio can be reached without a single instruction patch (all of it read off rbp-pi.bin;
   the same numbers are reproduced live by deck-probe.py):

   Every mixer channel finds the audio it mixes the same way -- MixerRouteMngr::getPlayerDataPointer
   (0x85898) = *(*(0x01149f08 + input*4 + 0x48) + 4). That is: the route table has one slot per
   EnMixerInput pointing at one of nine per-player entries, and the channel reads whichever buffer
   that entry holds. Nothing about the channel object says "deck". And MixerEngine::update (0x581d4)
   walks its whole input vector calling update() on every entry, so the two PC channels are already
   being mixed every block today -- they just carry silence.

   Which buffer slot a channel owns is fixed by the EnMixerInput, not by the class:
     master  = obj+0x20 for all seven inputs (MasterOutChannel::initSourcePointers 0x59778)
     cue     = obj+0x24 for inputs 0/1/2, obj+0x1c for input 6, obj+0x18 for inputs 3/4/5
                                               (HeadphoneChannel::initSourcePointers 0x591b8)
   UsbChannel::update (0x9f134) fills obj+0x20 when its input is 5 and obj+0x1c otherwise. So on
   input 5 the cue slot is never written, and on input 6 the master slot is never written. Aliasing
   the unread slot onto the written one -- one word each -- is the whole fix, and it is what the
   plan's "cue del deck 3 queda mudo" worry turns out to be.

   Two further facts make this a data-only job:
   - The route entries for inputs 5 and 6 are player slots 7 and 8 (USB_0/USB_1), whose objects are
     playengine::PlayerChannel instances that never allocate a buffer here (their +8 is NULL). Those
     two entries are ours for the taking; setPlayEngineDataPointer (0x85770) is a static setter.
   - New decks must come from createPlayer (0x604dc), which numbers them 2 and 3 -- the same numbers
     PREVIEW and MIC_0 hold -- because the players vector index IS the EnPlayerChannel. That does
     not matter as long as the decks' buffers are registered at entries 7/8 and entries 2/3 are
     handed back to preview/mic, which is exactly what re-registering does.

   Modes, chosen by the first letter of /root/pdj/rx3-decks4 (inside the chroot), read once at
   start-up so nothing here can affect a deck that does not ask for it:
     r = route test: feed deck 1 into input 5 as well. Proves the mixer half with a track that is
         already loaded and playing; deck 1 then sounds twice on the master bus, by design.
     t = tone: feed two shim-written sines (440 and 330 Hz) into inputs 5 and 6. Proves the whole
         path by ear with nothing loaded and the user's library untouched.
     f = full: also createPlayer() twice and hand entries 7/8 to them.
   Revert = remove the file and restart the player. The binary on disk never changes.
*/
#define PE_SINGLETON 0x011497d0   /* playengine::PlayEngine::_singletonInstance */
#define ME_SINGLETON 0x011493c0   /* mixerengine::MixerEngine::_singletonInstance */
#define VT_HEADPHONE (0x0418188+8)
#define VT_MASTEROUT (0x04181d8+8)
#define MIXER_ROUTE_MNGR 0x01149f08   /* djengine::MixerRouteMngr::m_stPlayerOutput: 9 entries of
                                        {channel, Float2*} at stride 8, then 7 route pointers at +0x48 */

static unsigned d34_rd(unsigned a){ return *(const unsigned*)a; }
static void d34_wr(unsigned a,unsigned v){ *(unsigned*)a=v; }
static char *d34_hex(char *p,unsigned v){ for(int i=28;i>=0;i-=4)*p++="0123456789abcdef"[(v>>i)&15]; return p; }
/* the input-channel object carrying this EnMixerInput (the vector at MixerEngine+0x00) */
static unsigned d34_input(unsigned me,unsigned want){
 unsigned b=d34_rd(me),e=d34_rd(me+4);
 if(!b||!e||e<b||((e-b)&3)||((e-b)>>2)>16)return 0;
 for(unsigned i=0;i<(e-b)/4;i++){unsigned o=d34_rd(b+4*i);if(o&&d34_rd(o+0x14)==want)return o;}
 return 0;
}
/* an object of a given class, wherever it sits among MixerEngine's vectors */
static unsigned d34_find(unsigned me,unsigned vtbl){
 for(unsigned off=0;off<0x100;off+=4){
  unsigned b=d34_rd(me+off),e=d34_rd(me+off+4),c=d34_rd(me+off+8);
  if(!b||!e||!c||e<b||c<e||((e-b)&3)||((e-b)>>2)>16)continue;
  for(unsigned i=0;i<(e-b)/4;i++){unsigned o=d34_rd(b+4*i);if(o&&d34_rd(o)==vtbl)return o;}
 }
 return 0;
}
static int d34_has(unsigned vecbase,unsigned val){
 unsigned b=d34_rd(vecbase),e=d34_rd(vecbase+4);
 if(!b||!e||e<b)return -1;
 for(unsigned i=0;i<(e-b)/4;i++)if(d34_rd(b+4*i)==val)return 1;
 return 0;
}
/* push_back, the way the firmware's own vectors are laid out. When there is no room the array is
   rebuilt through operator new (0xe328, the same call PlayEngine::createPlayer makes) -- the old
   array is left alone rather than freed: freeing memory the firmware's allocator handed out from a
   thread that is not the one that allocated it is not a risk worth taking for 40 bytes. */
static int d34_push(unsigned vecbase,unsigned val){
 unsigned b=d34_rd(vecbase),e=d34_rd(vecbase+4),c=d34_rd(vecbase+8);
 if(!b||!e||e<b||c<e||((e-b)&3))return 0;
 if(d34_has(vecbase,val))return 3;
 if(e<c){d34_wr(e,val);d34_wr(vecbase+4,e+4);return 1;}
 void *(*nw)(unsigned)=(void*)0xe328;
 unsigned n=(e-b)/4,head=(unsigned)nw((n+2)*4+8);
 if(!head)return 0;
 for(unsigned i=0;i<n;i++)d34_wr(head+4*i,d34_rd(b+4*i));
 d34_wr(head+4*n,val);
 d34_wr(vecbase,head);d34_wr(vecbase+4,head+4*(n+1));d34_wr(vecbase+8,head+4*(n+2));
 return 2;
}
static char *d34_kv(char *p,const char *k,unsigned v){while(*k)*p++=*k++;p=d34_hex(p,v);*p++=' ';return p;}
/* Mode 't' plays two tones where decks 3 and 4 will live, at different pitches, so "four decks
   sound" can be confirmed by ear without touching the user's library or depending on the loader.
   One cycle in a 64-float table, advanced in 16.16 -- no libm, because the shim is -nostdlib. */
static const float d34_sine[64]={
 0.0000f,0.0980f,0.1951f,0.2903f,0.3827f,0.4714f,0.5556f,0.6344f,0.7071f,0.7730f,0.8315f,0.8819f,
 0.9239f,0.9569f,0.9808f,0.9952f,1.0000f,0.9952f,0.9808f,0.9569f,0.9239f,0.8819f,0.8315f,0.7730f,
 0.7071f,0.6344f,0.5556f,0.4714f,0.3827f,0.2903f,0.1951f,0.0980f,0.0000f,-0.0980f,-0.1951f,-0.2903f,
 -0.3827f,-0.4714f,-0.5556f,-0.6344f,-0.7071f,-0.7730f,-0.8315f,-0.8819f,-0.9239f,-0.9569f,-0.9808f,
 -0.9952f,-1.0000f,-0.9952f,-0.9808f,-0.9569f,-0.9239f,-0.8819f,-0.8315f,-0.7730f,-0.7071f,-0.6344f,
 -0.5556f,-0.4714f,-0.3827f,-0.2903f,-0.1951f,-0.0980f};
static unsigned d34_tone_buf[2];static unsigned d34_tone_frames;static int d34_tone_on;
static void *d34_tone_thread(void *unused){
 unsigned ph3=0,ph4=0,n=d34_tone_frames?d34_tone_frames:64;
 /* The accumulator spans the whole 64-entry table, so the step per frame is hz/sample_rate*2^32.
    (The first attempt used hz*64*2^16/rate, which is a thousand times too slow: the buffer then
    held one sample for a thousand frames -- a DC offset on the master bus, not a tone.) */
 const unsigned s3=(unsigned)(440ULL*4294967296ULL/44100ULL),s4=(unsigned)(330ULL*4294967296ULL/44100ULL);
 for(;;){
  if(!d34_tone_on||!d34_tone_buf[0]||!d34_tone_buf[1]){usleep(50000);continue;}
  float *a=(float*)d34_tone_buf[0],*b=(float*)d34_tone_buf[1];
  for(unsigned i=0;i<n;i++){
   float x=d34_sine[(ph3>>26)&63],y=d34_sine[(ph4>>26)&63];
   a[2*i]=x;a[2*i+1]=x;b[2*i]=y;b[2*i+1]=y;
   ph3+=s3;ph4+=s4;
  }
  usleep(1000);   /* 64 frames at 44100 is 1.45ms; the mixer reads whatever is there */
 }
 return 0;
}

/* ---- Fase C: the side-door for the two decks the RX3 UI has no widgets for -------------------
   The firmware's own debug command shows the way. allinone_debug::load (0x1f65c) takes
   "<deck> <path>", memsets a 0x690-byte StTrackInfo, strncpy's the path into it, calls
   DjEngineIF::load (0x44ea4), and then polls DjEngineIF::isLoaded with a one-second timeout.
   Player::load (0x6367c) confirms the size: it memcpy's 0x690 bytes from the struct into
   player+0x7c4. So the struct is plain data, and a deck can be loaded without the browser, the DB,
   or a UI widget.

   Transport is clean too -- DjEngineIF::play (0x455b4) and pause (0x45744) tail-call
   PlayEngine::play (0x5d5f8) / pause (0x5d694), which only bounds-check the channel against the
   players vector and index it, so channels 2 and 3 reach the new players. isLoaded (0x5d3b0) DOES
   branch on channel 2 (it answers for the preview), so state is read off the player object instead.

   Commands are polled from /root/pdj/rx3-load.txt, one per line, `#` to comment:
     l <1-4> <path>   load          p <1-4>   play
     s <1-4>   pause  u <1-4>   unload
     c <from> <to>    load whatever <from> is playing into <to>, by the path the engine already
                      holds (DjEngineIF::getFilePath 0x45504 -> Player::getFilePath 0x63ab4). This
                      is the one that tests decks 3/4 without touching the user's library: it
                      duplicates a track the operator already loaded, and reads no directory.
                      Note getFilePath (0x5d59c) DOES branch on channel 2, so it answers for the
                      preview there -- copy from a real deck (1 or 2), not from deck 3.
   The file is re-read every 500 ms and only acted on when it changes, so loading a track is
   "echo 'l 3 /media/usb1/sda1/Contents/x.wav' > .../rx3-load.txt" from the shell. This is a test and
   bring-up surface, not the product path: a real load needs the rekordbox StTrackInfo (with its
   analyze_path) to get waveforms and beatgrids, and that comes with the browser work.
*/
static char d34_prev[1024];
static char d34_track[0x690] __attribute__((aligned(8)));
static void deck34_setup(void);            /* defined below; the poll thread may be the one that runs it */
static void d34_view(int want,char *out,char **endp);   /* defined below: which two decks the screen shows */
static unsigned d34_widgets[2];static unsigned char d34_widget_was[2];
static unsigned D34_e2;      /* second PlayEngine, mode 'e' */
static unsigned D34_orig[9]; /* route entries as the first engine left them */
static void d34_find_widgets(void);
static int d34_copy(char *dst,const char *src,int n){int i=0;while(i<n-1&&src[i]){dst[i]=src[i];i++;}dst[i]=0;return i;}
/* Load `path` into deck `ch` (0-based) the way allinone_debug::load does, and report what the
   player ended up holding. Returns the firmware's own load() result. */
static int d34_load(int ch,const char *path,char **end){
 for(int i=0;i<(int)sizeof(d34_track);i+=4)*(unsigned*)(void*)(d34_track+i)=0;
 d34_copy(d34_track,path,(int)sizeof(d34_track));
 int r;
 if(D34_e2&&ch>=2)r=((int(*)(void*,int,const char*))0x5d280)((void*)D34_e2,ch-2,d34_track);  /* PlayEngine::load */
 else r=((int(*)(void*,int,const char*))0x44ea4)(0,ch,d34_track);   /* DjEngineIF::load */
 unsigned pe=*(const unsigned*)0x011497d0,b=pe?*(const unsigned*)(pe+0x0c):0,e=pe?*(const unsigned*)(pe+0x10):0;
 /* the players vector, not the render list: deck N is players[N-1] */
 unsigned pl=(b&&e>b&&(e-b)/4>ch)?*(const unsigned*)(b+4*ch):0;
 if(end)*end=(char*)pl;
 return r;
}
/* What inputs 5 and 6 hear, kept so it can be switched while the deck plays. The mode file used to
   be read once at start-up, which meant testing "the real players" after testing "the tone" cost a
   player restart -- and a restart unloads whatever the operator had on deck 1, which is the thing
   you need in order to test a copy. The registration is three pointer writes, so it is worth being
   able to do it live. Creating players is not live-safe in the same way (it grows the render vector
   the audio thread is walking), so 'f'/'b' reached at runtime only work if the players were made at
   start-up; the log says so rather than pretending. */
static struct {
 unsigned obj5,obj6,buf5m,buf6c,p3,p4,buf3,buf4,tone3,tone4,prevbuf,micbuf,usb7,usb8,frames;
 char ready,applied;
} D34;
static void d34_apply(char m);

static void d34_cmd(char *line){
 char *p=line;
 while(*p==' '||*p=='\t')p++;
 if(!*p||*p=='#'||*p=='\n')return;
 char op=*p++;
 while(*p==' '||*p=='\t')p++;
 if(*p<'1'||*p>'9')return;
 int ch=*p-'1';p++;
 while(*p==' '||*p=='\t')p++;
 char *nl=strchr(p,'\n');if(nl)*nl=0;
 char out[256],*q=out;
 const char *t="deck34 cmd ";while(*t)*q++=*t++;*q++=op;*q++=' ';q=putnum(q,ch+1);
 if(op=='v'){d34_view(ch>=2?1:0,out,&q);}
 /* There was an 'L <3|4>' here: point a widget at the target, send LOAD, put it back. Measured
    wrong: the UI's load dispatch is hard-wired to channels 1/2 and never consults the widget
    byte, so LOAD ch3 does nothing and LOAD ch1 with a flipped widget still loads player 0.
    The byte redirects drawing only. Loading decks 3/4 is still open -- see HANDOFF-4DECK.md. */
 else if(op=='c'){
  /* duplicate: take the path the source deck already holds and load it into the target. Reads no
     directory, so it exercises decks 3/4 without going near the user's library. */
  if(*p<'1'||*p>'9')return;
  int to=*p-'1';
  const char *src=((const char*(*)(void*,int))0x45504)(0,ch);       /* DjEngineIF::getFilePath */
  char *pl=0;
  int r=src&&*src?d34_load(to,src,&pl):0;
  const char *f=" copy->";while(*f)*q++=*f++;q=putnum(q,to+1);
  const char *g=" load=";while(*g)*q++=*g++;q=putnum(q,r);
  const char *h=" trackid=";while(*h)*q++=*h++;q=d34_hex(q,pl?*(const unsigned*)(pl+0xadc):0);
  const char *i=" path=";while(*i)*q++=*i++;
  int n=0;while(src&&src[n]&&n<60){*q++=src[n];n++;}
 }else if(op=='l'){
  char *pl=0;
  int r=d34_load(ch,p,&pl);
  const char *f=" -> load=";while(*f)*q++=*f++;q=putnum(q,r);
  const char *g=" trackid=";while(*g)*q++=*g++;q=d34_hex(q,pl?*(const unsigned*)(pl+0xadc):0);
 }else if(op=='p'){((int(*)(void*,int,int,int,int))0x455b4)(0,ch,0,0,0);const char *f=" -> play";while(*f)*q++=*f++;}
 else if(op=='s'){((int(*)(void*,int,int,int,int))0x45744)(0,ch,0,0,0);const char *f=" -> pause";while(*f)*q++=*f++;}
 else if(op=='u'){((int(*)(void*,int,int,unsigned char))0x44f5c)(0,ch,0,0);const char *f=" -> unload";while(*f)*q++=*f++;}
 else return;
 *q++='\n';write(2,out,q-out);
 int fd=open("/tmp/rx3-deck34.txt",O_WRONLY|O_APPEND,0644);if(fd>=0){write(fd,out,q-out);close(fd);}
}
/* ---- which two decks the screen shows ------------------------------------------------------------
   The RX3 renders exactly two deck widgets: ui::PlayerInnards, one per side. Each carries its
   UiObject::Channel in a single byte at +0x26 (uif::UiObject's ctor: `uxtb r5,r2; strb r5,[r0,#0x26]`),
   and the values on a live deck are 1 and 2 -- the same numbering the key queue uses. Everything the
   widget draws and everything it does to the engine goes through that number.

   So the screen can show decks 3 and 4 by setting the two bytes to 3 and 4: the firmware's own
   renderer draws the new players (waveform, cues, tempo), and its own LOAD path -- the one that
   works -- loads into them. That is also the answer to the load crash: DjEngineIF::load called
   directly on channel 2 kills the player, because the reader owner behind [player+0xf20] is not in
   the state the real decks' are; going through the UI does whatever bookkeeping that path does.

   The bytes are saved on first sight so the view can be put back exactly. */
#define VT_PLAYERINNARDS (0x004d1958+8)

static int d34_scan_regions,d34_scan_hits;
static void d34_find_widgets(void){
 if(d34_widgets[0]&&d34_widgets[1])return;
 static char buf[262144];int fd=open("/hostproc/self/maps",O_RDONLY);if(fd<0)return;
 int n=0,r;while(n<(int)sizeof(buf)-1&&(r=read(fd,buf+n,sizeof(buf)-1-n))>0)n+=r;close(fd);buf[n]=0;
 d34_scan_regions=0;d34_scan_hits=0;
 for(char *line=buf;*line;){
  unsigned lo,hi;char perm[5];
  if(sscanf(line,"%x-%x %4s",&lo,&hi,perm)==3&&perm[0]=='r'&&perm[1]=='w'&&hi-lo<=(64u<<20)){
   d34_scan_regions++;
   for(unsigned *w=(unsigned*)lo;w<(unsigned*)hi-1;w++)
    if(*w==VT_PLAYERINNARDS){
     d34_scan_hits++;
     unsigned char c=((unsigned char*)w)[0x26];   /* byte offset, not word: w is unsigned* */
     if((c==1||c==2)&&!d34_widgets[c-1]){d34_widgets[c-1]=(unsigned)w;d34_widget_was[c-1]=c;}
     if(d34_widgets[0]&&d34_widgets[1])return;
    }
  }
  char *nl=strchr(line,'\n');if(!nl)break;line=nl+1;
 }
}
static void d34_view(int want,char *out,char **endp){
 d34_find_widgets();
 char *q=endp?*endp:out;
 const char *t="deck34 view ";while(*t)*q++=*t++;
 if(!d34_widgets[0]||!d34_widgets[1]){const char *f="widgets not found regions=";while(*f)*q++=*f++;
  q=putnum(q,d34_scan_regions);const char *g=" hits=";while(*g)*q++=*g++;q=putnum(q,d34_scan_hits);
  if(endp)*endp=q;return;}
 for(int i=0;i<2;i++){
  unsigned char *ch=(unsigned char*)(d34_widgets[i]+0x26);
  const char *f=(i?" b":" a");while(*f)*q++=*f++;q=putnum(q,*ch);
  *ch=(unsigned char)(want<0?d34_widget_was[i]:(want?3+i:1+i));
  const char *g="->";while(*g)*q++=*g++;q=putnum(q,*ch);
 }
 if(endp)*endp=q;
}
static void d34_poll(void){
 /* the mode file first: switching r/t/f/b is three pointer writes, and being able to do it without
    restarting the player is the difference between testing a copy now and making the operator load
    their track again after a reboot */
 char m=0;
 {int f=open("/root/pdj/rx3-decks4",O_RDONLY);
  if(f>=0){char b[4]={0};if(read(f,b,1)>0)m=b[0];close(f);}
  if(m!='r'&&m!='f'&&m!='t'&&m!='b'&&m!='e')m=0;}
 if(m&&!D34.ready){
  /* Deliberately does NOT build the decks. It tried to, once: createPlayer() from the poll thread
     while the deck was running produced a second Player whose vtable was a float bit pattern, and
     the player died -- which is also what the two "rbp-pi is gone" restarts at 22:53 and 23:05 were,
     nobody else's doing. Growing the render vector that the audio thread is walking is the one part
     of this that is not safe to do live, so the flag has to be in place before the player starts. */
  const char s[]="deck34: flag appeared while running -- restart the player to build the extra decks\n";
  write(2,s,sizeof(s)-1);
  D34.applied=1;                     /* say it once per flag, not twice a second */
 }else if(D34.ready&&m!=D34.applied)d34_apply(m);   /* including m==0: the flag was taken away */
 int fd=open("/root/pdj/rx3-load.txt",O_RDONLY);if(fd<0)return;
 char buf[1023];int n=0,r;
 while(n<(int)sizeof(buf)-1&&(r=read(fd,buf+n,sizeof(buf)-1-n))>0)n+=r;
 close(fd);buf[n]=0;
 if(!strcmp(buf,d34_prev))return;             /* acted on once per change */
 strcpy(d34_prev,buf);
 char *s=buf;
 while(*s){char *nl=strchr(s,'\n');if(nl)*nl++=0;else nl=s+strlen(s);d34_cmd(s);s=nl;}
}
static void *d34_cmd_thread(void *unused){
 for(;;){usleep(500000);d34_poll();}
 return 0;
}
/* ---- Volume for the two decks that have no channel strip ---------------------------------------
   The RX3 has faders for CH_0/CH_1 and nothing else, so decks 3/4 have no UI to mix them with. The
   FLX6 does have two more channel strips, and its knobs send CC on MIDI ch 2/3, which the bridge
   used to drop. Those now arrive here as key 0xFFFC with channel = 3 or 4 and analog = 0..1, and go
   to DjEngineIF::setDigitalTrim(EnMixerInput,float) (0x4c464 -> MixerEngine 0x56e14), the same call
   the firmware's own trim knobs use, on inputs 5 and 6. getDigitalTrim (0x4c51c) reads it back, and
   the value is logged with it: whether a UsbChannel honours the trim is an empirical question, not
   one the disassembly settles, and the answer decides whether the mixer half of decks 3/4 is a trim
   write or a gain-field write. */
static void d34_trim(int deck,float v,char *out,char **endp){
 if(deck<3||deck>4)return;
 int input=deck+2;
 ((void(*)(void*,int,float))0x4c464)(0,input,v);
 float back=((float(*)(void*,int))0x4c51c)(0,input);
 /* Measured: setDigitalTrim round-trips (sent 0.5, read 0.5) but the master amplitude does not move
    -- a UsbChannel does not apply the digital trim, it multiplies by obj+0xd8, the gain that
    setValidStatus sets to getGain() (0x3f2d46d1 = 0.676862). So the fader writes that gain, scaled
    by the channel's own unity, and +0xd0 with it because update() ramps +0xd8 toward it and would
    otherwise pull the fader back to full. +0xc8 is the ramp step; zeroing it holds the value. */
 {unsigned me=*(const unsigned*)ME_SINGLETON;unsigned obj=me?d34_input(me,(unsigned)input):0;
  if(obj){
   /* The gain is a PAIR: update() does `vldr d16,[r4,#0xd8]` -- a 64-bit load -- and multiplies
      stereo frames with it, so +0xd8 is the left gain and +0xdc the right. Writing one of them
      leaves the other at full and the level barely moves, which is exactly what the first attempt
      measured (peak 0.6769 with +0xd8 at 0.1692: the right channel was still unity). Same for the
      target at +0xd0. Both halves, always. */
   float gv=v*0.676862f;unsigned bits;memcpy(&bits,&gv,4);
   *(unsigned*)(obj+0xd0)=bits;*(unsigned*)(obj+0xd4)=bits;
   *(unsigned*)(obj+0xd8)=bits;*(unsigned*)(obj+0xdc)=bits;
   *(unsigned*)(obj+0xc8)=0;*(unsigned*)(obj+0xcc)=0;}}
 char *q=endp?*endp:out;
 const char *t="deck34 trim d";while(*t)*q++=*t++;*q++='0'+deck;const char *f=" sent=";while(*f)*q++=*f++;
 q=putf(q,v);const char *g=" read=";while(*g)*q++=*g++;q=putf(q,back);
 if(endp)*endp=q;
}
/* ---- transport for the two decks with no UI ----------------------------------------------------
   The RX3's transport keys (play 0x4101, cue 0x4102, pads) go through the UI's key queue, which
   addresses decks by channel 1/2 and has no widget for a third or fourth -- so a key cannot reach
   them. The engine can: DjEngineIF::play/pause/isPlaying take an EnPlayerChannel and tail-call
   PlayEngine functions that only bounds-check the channel and index the players vector, so channels
   2 and 3 are our new players. (isLoaded and getFilePath are the ones that branch on channel 2 and
   answer for the preview; neither is needed to start or stop a deck.)

   So the bridge sends these as pseudo-keys with channel = 3 or 4, handled before the range check
   that would reject that channel:
     0xFFF9 toggle play/pause      0xFFF8 tempo (analog, signed -1..1)
     0xFFF7 cue (operation 0 press, 2 release)
*/
static void d34_transport(int deck,int what,int op,float v,char *out,char **endp){
 if(deck<3||deck>4)return;
 int ch=deck-1;
 void *eng=D34_e2&&deck>=3?(void*)D34_e2:0;
 if(eng)ch=deck-3;
 int (*playing)(void*,int)=(void*)0x45984;
 void (*play)(void*,int,int,int,int)=(void*)0x455b4;
 void (*pause)(void*,int,int,int,int)=(void*)0x45744;
 void (*cue)(void*,int,int)=(void*)0x47914;        /* backCueToStandby(EnPlayerChannel,bool) */
 void (*tempo)(void*,int,float)=(void*)0x45e64;    /* setTempoSlider(EnPlayerChannel,float)  */
 char *q=endp?*endp:out;
 const char *t="deck34 xport d";while(*t)*q++=*t++;*q++='0'+deck;
 const char *w=" what=";while(*w)*q++=*w++;q=putnum(q,what);
 if(what==0){
  int was=eng?((int(*)(void*,int))0x5d880)(eng,ch):playing(0,ch);
  if(was){if(eng)((void(*)(void*,int,int,int,int))0x5d694)(eng,ch,0,0,0);else pause(0,ch,0,0,0);}
  else{if(eng)((void(*)(void*,int,int,int,int))0x5d5f8)(eng,ch,0,0,0);else play(0,ch,0,0,0);}
  const char *f=" was_playing=";while(*f)*q++=*f++;q=putnum(q,was);
  const char *g=" now=";while(*g)*q++=*g++;q=putnum(q,eng?((int(*)(void*,int))0x5d880)(eng,ch):playing(0,ch));
 }else if(what==1){cue(0,ch,op==0?1:0);const char *f=" down=";while(*f)*q++=*f++;q=putnum(q,op==0?1:0);}
 else if(what==2){tempo(0,ch,v);const char *f=" sent=";while(*f)*q++=*f++;q=putf(q,v);
  float (*gettempo)(void*,int)=(void*)0x45f24;const char *g=" read=";while(*g)*q++=*g++;q=putf(q,gettempo(0,ch));}
 if(endp)*endp=q;
}
/* ---- a second PlayEngine: decks 3/4 with the firmware's own full machinery ---------------------
   createPlayer() on the running engine gives a Player whose load never reaches a reader and whose
   TimeStretch has no stream: the audio thread then dereferences NULL in
   dsp::TimeStretch::getStreamAt and the deck dies. The per-deck wiring that makes a load work is
   done by the PlayEngine construction path, not by createPlayer alone.

   So mode 'e' does not add players to the running engine at all: it constructs a SECOND PlayEngine
   (ctor 0x60ac8, object size 0x70 as PlayEngine::getInstance allocates), which builds its own two
   fully-wired players, and then:
     - restores route entries 0..6 to what the first engine had (the second ctor registers its own
       players under channels 0/1 and its preview/mic/ext/usb under 2..8, clobbering the first's),
     - points entries 7/8 -- the ones mixer inputs 5/6 read -- at the second engine's players,
     - appends those two players to the FIRST engine's render vector, so the audio callback drives
       them; a Player is self-contained (its ctor takes only a channel), so this is legal.
   Loads and transport for decks 3/4 then go to the second engine's own PlayEngine::load/play/pause,
   which is the path that works for its decks 1/2. */
static void d34_engine2(void){
 void *(*nw)(unsigned)=(void*)0xe328;
 void (*reg)(int,void*)=(void*)0x85770;
 unsigned e2=(unsigned)nw(0x70);
 if(!e2)return;
 ((void(*)(void*))0x60ac8)((void*)e2);
 /* The ctor builds the players but does not give them audio buffers: that is
    PlayEngine::changeBufferSize, which the audio setup calls for the first engine only. Without it
    their Float2 stays NULL and there is nothing to route. 64 frames is the period this build runs
    (derived from the mixer channel buffer spacing, same number the first engine got). */
 ((void(*)(void*,int))0x5d150)((void*)e2,64);
 D34_e2=e2;
 unsigned pe=d34_rd(PE_SINGLETON);
 unsigned b=d34_rd(e2+0x0c),e=d34_rd(e2+0x10);
 if(!b||e<b+8){const char m[]="deck34: second engine has no players\n";write(2,m,sizeof(m)-1);D34_e2=0;return;}
 unsigned q0=d34_rd(b),q1=d34_rd(b+4);
 for(int i=0;i<7;i++)reg(i,(void*)D34_orig[i]);
 reg(7,(void*)d34_rd(q0+8));reg(8,(void*)d34_rd(q1+8));
 d34_push(pe+0x00,q0);d34_push(pe+0x00,q1);
 char line[128],*p=line;const char *t="deck34 engine2=";while(*t)*p++=*t++;p=d34_hex(p,e2);
 const char *u=" q0=";while(*u)*p++=*u++;p=d34_hex(p,q0);const char *v=" q1=";while(*v)*p++=*v++;p=d34_hex(p,q1);
 *p++='\n';write(2,line,p-line);
 int fd=open("/tmp/rx3-deck34.txt",O_WRONLY|O_APPEND,0644);if(fd>=0){write(fd,line,p-line);close(fd);}
}
static void d34_apply(char m){
 if(!D34.ready)return;
 void (*reg)(int,void*)=(void*)0x85770;
 d34_tone_on=(m=='t'||m=='b');
 if(m=='r'){
  unsigned pe=d34_rd(PE_SINGLETON);
  reg(7,(void*)(pe?d34_rd(d34_rd(pe+0x0c)+8):0));
  reg(8,0);
 }else if(m=='t'||m=='b'){
  if(!D34.tone3){D34.tone3=(unsigned)((void*(*)(unsigned))0xe328)(8192);
   D34.tone4=(unsigned)((void*(*)(unsigned))0xe328)(8192);
   if(!D34.tone3||!D34.tone4){D34.tone3=D34.tone4=0;return;}
   for(int i=0;i<2048;i++){((unsigned*)D34.tone3)[i]=0;((unsigned*)D34.tone4)[i]=0;}
   d34_tone_buf[0]=D34.tone3;d34_tone_buf[1]=D34.tone4;d34_tone_frames=D34.frames;}
  if(m=='b'&&!D34.p3){const char s[]="deck34: 'b' needs players made at start-up, tone only\n";write(2,s,sizeof(s)-1);}
  reg(7,(void*)D34.tone3);reg(8,(void*)D34.tone4);
 }else if(m=='f'){
  if(!D34.p3){const char s[]="deck34: 'f' reached at runtime but the players were never made -- restart the player\n";write(2,s,sizeof(s)-1);return;}
  reg(7,(void*)D34.buf3);reg(8,(void*)D34.buf4);
 }else{
  reg(7,(void*)D34.usb7);reg(8,(void*)D34.usb8);      /* the flag is gone: back to the two PC channels */
  d34_tone_on=0;
 }
 D34.applied=m;
 char line[96],*p=line;const char *t="deck34 applied mode=";while(*t)*p++=*t++;*p++=m?m:'-';*p++='\n';
 write(2,line,p-line);
 int fd=open("/tmp/rx3-deck34.txt",O_WRONLY|O_APPEND,0644);if(fd>=0){write(fd,line,p-line);close(fd);}
}
static void deck34_setup(void){
 char mode=0;
 {int fd=open("/root/pdj/rx3-decks4",O_RDONLY);if(fd>=0){char b[4]={0};if(read(fd,b,1)>0)mode=b[0];close(fd);}}
 if(mode!='r'&&mode!='f'&&mode!='t'&&mode!='b'&&mode!='e')return;
 /* One log per player start. Truncating here, before anything is written, so the mode line and the
    apply line from d34_apply are not erased by the summary at the end of this function -- which is
    what an O_TRUNC on the summary's own open did. */
 {int fd=open("/tmp/rx3-deck34.txt",O_WRONLY|O_CREAT|O_TRUNC,0644);if(fd>=0)close(fd);}
 unsigned me=d34_rd(ME_SINGLETON),pe=d34_rd(PE_SINGLETON);
 if(!me||!pe){const char m[]="RX3 deck34: engines not up yet, giving up\n";write(2,m,sizeof(m)-1);return;}
 unsigned obj5=d34_input(me,5),obj6=d34_input(me,6);
 unsigned hp=obj5?d34_find(me,VT_HEADPHONE):0,mo=obj6?d34_find(me,VT_MASTEROUT):0;
 if(!obj5||!obj6||!hp||!mo){
  const char m[]="RX3 deck34: objects missing (obj5/obj6/hp/mo)\n";write(2,m,sizeof(m)-1);return;
 }
 void (*reg)(int,void*)=(void*)0x85770;             /* MixerRouteMngr::setPlayEngineDataPointer */
 void (*hp_init)(void*)=(void*)0x591b8;             /* HeadphoneChannel::initSourcePointers */
 void (*mo_init)(void*)=(void*)0x59778;             /* MasterOutChannel::initSourcePointers */
 void (*valid)(void*,int,int)=(void*)0x50430;       /* DjEngineIF::setInputChValidStatus */
 for(int i=0;i<9;i++)D34_orig[i]=d34_rd(MIXER_ROUTE_MNGR+i*8+4);
 if(mode=='e'){
  D34.obj5=obj5;D34.obj6=obj6;D34.buf5m=d34_rd(obj5+0x20);D34.buf6c=d34_rd(obj6+0x1c);
  D34.ready=1;
  d34_engine2();
  d34_wr(obj5+0x18,d34_rd(obj5+0x20));d34_wr(obj6+0x20,d34_rd(obj6+0x1c));
  {int a=d34_push(hp+0x14,obj5),b2=d34_push(mo+0x14,obj6);(void)a;(void)b2;}
  hp_init((void*)hp);mo_init((void*)mo);
  valid(0,5,1);valid(0,6,1);
  D34.applied='e';
  return;
 }
 unsigned buf5m=d34_rd(obj5+0x20),buf6c=d34_rd(obj6+0x1c);
 unsigned prev=d34_rd(d34_rd(pe+0x18));             /* the PlayerPreview object */
 unsigned prevbuf=prev?d34_rd(prev+8):0;
 unsigned mic=0,micbuf=0;
 {unsigned b=d34_rd(pe),e=d34_rd(pe+4);              /* the render list: 9 objects, index 3 = MIC_0 */
  if(b&&e>b&&((e-b)&3)==0&&(e-b)/4<=16){mic=d34_rd(b+4*3);if(mic)micbuf=d34_rd(mic+8);}}
 /* What inputs 5/6 pointed at before we touched anything: the USB_0/USB_1 player entries. Saved so
    taking the flag away puts the mixer back exactly as the firmware left it, without a restart. */
 unsigned usb7=0,usb8=0;
 {unsigned e7=d34_rd(MIXER_ROUTE_MNGR+0x48+7*4),e8=d34_rd(MIXER_ROUTE_MNGR+0x48+8*4);
  usb7=e7?d34_rd(e7+4):0;usb8=e8?d34_rd(e8+4):0;}
 unsigned p3=0,p4=0,buf3=0,buf4=0;
 /* The period size, which nothing stores in the open. InputChannel::changeBufferSize (0x9d5b4)
    allocates the four buffers of a channel back to back, so the gap between two of them is the
    allocator header plus the payload: (0x208-8)/8 = 64 frames on this build. If it were wrong the
    tone and level readings below would come out distorted or silent rather than merely quiet. */
 int frames=0;
 {unsigned g=d34_rd(obj5+0x1c)-buf5m;
  if(g>16&&((g-8)%8)==0)frames=(int)((g-8)/8);
  if(frames<8||frames>4096)frames=64;}
 void *(*nw)(unsigned)=(void*)0xe328;                /* operator new(unsigned), as createPlayer uses */
 if(mode=='f'||mode=='b'){
  void *(*mk)(void*)=(void*)0x604dc;                 /* PlayEngine::createPlayer() */
  void (*buf)(void*,int)=(void*)0x61ca0;             /* playengine::Player::changeBufferSize(int) */
  p3=(unsigned)mk((void*)pe);p4=(unsigned)mk((void*)pe);
  if(!p3||!p4){const char m[]="RX3 deck34: createPlayer failed\n";write(2,m,sizeof(m)-1);return;}
  buf((void*)p3,frames);buf((void*)p4,frames);
  buf3=d34_rd(p3+8);buf4=d34_rd(p4+8);
  /* PlayEngine::update (0x5d1a0) drives the vector at pe+0x00, not the players vector at +0x0c that
     createPlayer appends to -- the PlayEngine ctor pushes each new player there itself (0x60b40),
     and a player missing from that list is a player that never renders. */
  d34_push(pe+0x00,p3);d34_push(pe+0x00,p4);
  /* createPlayer numbers the new decks 2 and 3, which are the numbers PREVIEW and MIC_0 already
     hold, and initResources registers each player's buffer under its own number. So hand entries 2
     and 3 straight back to preview and mic: what the mixer needs is the buffer, and inputs 5 and 6
     already point at entries 7 and 8. */
  reg(2,(void*)prevbuf);reg(3,(void*)micbuf);
 }
 D34.obj5=obj5;D34.obj6=obj6;D34.buf5m=buf5m;D34.buf6c=buf6c;
 D34.p3=p3;D34.p4=p4;D34.buf3=buf3;D34.buf4=buf4;
 D34.prevbuf=prevbuf;D34.micbuf=micbuf;D34.usb7=usb7;D34.usb8=usb8;D34.frames=(unsigned)frames;
 D34.ready=1;
 /* The tone thread runs whenever the decks are set up at all; it idles while the mode is not one
    that wants it, so switching to 't' at runtime does not need a new thread. */
 {unsigned long th;pthread_create(&th,0,d34_tone_thread,0);}
 d34_apply(mode);
 (void)nw;
 /* alias the slot each output reads onto the slot UsbChannel::update writes */
 d34_wr(obj5+0x18,buf5m);
 d34_wr(obj6+0x20,buf6c);
 /* put input 5 on the headphones and input 6 on the master, then let the firmware rebuild both
    resolved arrays from its own source vectors */
 int a=d34_push(hp+0x14,obj5),b=d34_push(mo+0x14,obj6);
 hp_init((void*)hp);mo_init((void*)mo);
 /* A UsbChannel multiplies by a ramp that only a valid status starts, and both PC channels report
    +0xd8 = 0: silent whatever is routed to them. */
 valid(0,5,1);valid(0,6,1);
 {
  char line[256],*p=line;
  const char *t="deck34 mode=";while(*t)*p++=*t++;*p++=mode;*p++=' ';
  p=d34_kv(p,"obj5=",obj5);p=d34_kv(p,"obj6=",obj6);p=d34_kv(p,"hp=",hp);p=d34_kv(p,"mo=",mo);
  p=d34_kv(p,"push_hp=",(unsigned)a);p=d34_kv(p,"push_mo=",(unsigned)b);
  p=d34_kv(p,"frames=",frames);p=d34_kv(p,"p3=",p3);p=d34_kv(p,"p4=",p4);
  p=d34_kv(p,"buf3=",buf3);p=d34_kv(p,"buf4=",buf4);p=d34_kv(p,"tone3=",D34.tone3);p=d34_kv(p,"tone4=",D34.tone4);
  p=d34_kv(p,"prev=",prevbuf);p=d34_kv(p,"mic=",micbuf);
  p=d34_kv(p,"hpcount=",d34_rd(hp+0x44));p=d34_kv(p,"mocount=",d34_rd(mo+0x70));
  p=d34_kv(p,"g5=",d34_rd(obj5+0xd8));p=d34_kv(p,"g6=",d34_rd(obj6+0xd8));
  *p++='\n';write(2,line,p-line);
  int fd=open("/tmp/rx3-deck34.txt",O_WRONLY|O_APPEND,0644);if(fd>=0){write(fd,line,p-line);close(fd);}
 }
 /* Report what each input carries. DjEngineIF::getInputChLevelMono returns an INDEX into the
    firmware's own meter table (0x9d6b0 walks a 43-entry list of thresholds and returns 0..42, or a
    value loaded from [table+0x150]), not a linear level -- so it is printed as raw hex. The first
    version printed it with putnum and the worst-case reading came out as the bit pattern of
    INT_MIN, which printed as punctuation instead of a number. */
 unsigned lv[7]={0,0,0,0,0,0,0};
 unsigned long long (*level)(void*,int)=(void*)0x50170;   /* DjEngineIF::getInputChLevelMono */
 for(int pass=0;pass<50;pass++){
  usleep(100000);
  for(int i=0;i<7;i++){unsigned long long v=(unsigned long long)(long long)level(0,i);if(v>lv[i])lv[i]=v;}
 }
 {
  char line[200],*p=line;const char *t="deck34 meter(max of 50):";while(*t)*p++=*t++;
  for(int i=0;i<7;i++){*p++=' ';p=d34_hex(p,(unsigned)lv[i]);}
  *p++='\n';write(2,line,p-line);
  int fd=open("/tmp/rx3-deck34.txt",O_WRONLY|O_APPEND,0644);if(fd>=0){write(fd,line,p-line);close(fd);}
 }
}
static void *setup_thread(void *unused){
 /* Crossfader assignment normally comes from the CROSS FADER CURVE panel switch (one position = THRU, which leaves the
    crossfader inert). Assign CH1=A, CH2=B the way the firmware's own "mixeron" debug command does, once the engine exists. */
 while(!*(void *volatile *)0x011493c0)sleep(1);
 void (*xf_assign)(void*,int,int)=(void*)0x4cc0c;  /* djengine::DjEngineIF::setCrossFaderAssign(EnMixerInput,EnCrossFaderAssign); uses the global engine */
 xf_assign(0,0,1);xf_assign(0,1,2);
 /* Player-to-mixer routing normally follows the INPUT SELECT panel switches; without them both mixer inputs end up fed by
    player 1. Route player 1 -> CH1 and player 2 -> CH2 (djengine::DjEngineIF::setRoute(EnPlayerChannel,EnMixerInput)). */
 sleep(5);
 void (*route)(void*,int,int)=(void*)0x50598;
 route(0,0,0);route(0,1,1);
 const char routed[]="RX3 mixer routing: player1->CH1, player2->CH2, crossfader A/B\n";write(2,routed,sizeof(routed)-1);
 fpscount_install();
 fpscount_log();
 deck34_setup();   /* Fase B: no-op unless /root/pdj/rx3-decks4 asks for it (see the block above) */
 /* The command thread runs whether or not the decks were set up: it is what notices the flag file
    appearing, the load file changing, and a mode switch -- all without restarting the player, which
    would throw away whatever the operator has loaded. */
 {unsigned long ct;pthread_create(&ct,0,d34_cmd_thread,0);}
 const char *(*keyname)(void*)=(void*)0x37cde4;
 int names=open("/tmp/rx3-keycodes.txt",O_WRONLY|O_CREAT|O_TRUNC,0644);
 if(names>=0){
  uint32_t key[16]={0};const char *last=0;
  for(unsigned i=0;i<0x9000;i++){
   key[2]=i;const char *name=keyname(key);
   if(name&&name!=last){char hex[6];for(int j=0;j<4;j++)hex[j]="0123456789abcdef"[(i>>(12-j*4))&15];hex[4]=' ';hex[5]=0;write(names,hex,5);write(names,name,strlen(name));write(names,"\n",1);last=name;}
  }
  close(names);
 }
 return 0;
}
/* Start-up quantize (rx3-start.sh sends key 0xFFFE once the sticks are attached, since a stick's MY SETTINGS can set
   it per deck): RX3_QUANTIZE=on|off sets both decks; anything else leaves them alone. UiSetQuantizeOnOff(deck index,
   on) hands the change to the UI thread as a message, so calling it from here is safe. */
extern char *getenv(const char*);
static void apply_quantize(void){
 const char *q=getenv("RX3_QUANTIZE");if(!q)return;
 int on=!strcmp(q,"on");if(!on&&strcmp(q,"off"))return;
 void (*set)(int,int)=(void*)0xfe184;set(0,on);set(1,on);
 const char m1[]="RX3 quantize: both decks on\n",m0[]="RX3 quantize: both decks off\n";
 if(on)write(2,m1,sizeof(m1)-1);else write(2,m0,sizeof(m0)-1);
}
static void *control_thread(void *unused){
 sleep(3);
 int fd=open("/dev/rx3-control",O_RDWR);
 if(fd<0)return 0;
 void *manager=0;
 while(!manager){void *root=*(void *volatile *)0x026867c0;if(root)manager=*(void **)((char*)root+0x64);if(!manager)sleep(1);}
 while(!*(void *volatile *)0x011493c0)sleep(1); /* RACEFIX: wait DjEngineIF ready (raceshim delays fw threads) */
 sleep(6); /* RACEFIX: let delayed panel/input threads finish init before ungating */
 {void *root=*(void *volatile *)0x026867c0;if(root)manager=*(void **)((char*)root+0x64);} /* RACEFIX refresh */
 /* The two physical panel CPUs normally release this startup input gate. */
 ((void (*)(void*,int))0x37c8d8)(manager,3);
 void (*sendkey)(void*,int,int,int,long,float,long)=(void*)0x37ad64;
 for(int ch=1;ch<=2;ch++){
  const int keys[]={0x5019,0x501a,0x501b,0x501c,0x509d,0x501e};
  for(int i=0;i<6;i++)sendkey(manager,keys[i],4,ch,0,i==5?1.f:.5f,0);
 }
 sendkey(manager,0x6017,4,0,0,.5f,0);
 sendkey(manager,0x4403,4,0,0,.6f,0);
 sendkey(manager,0x4406,4,0,0,.5f,0);
 sendkey(manager,0x4405,4,0,0,0.f,0);
 sendkey(manager,0x5020,0,1,0,0.f,0);
 sendkey(manager,0x5020,2,1,0,0.f,0);
 /* Mixer setup and the key-name dump wait for the engine and take several seconds; do them on their own thread so
    the screen accepts SOURCE/BROWSE/touch as soon as it is drawn. Presses made before then queue in the FIFO. */
 unsigned long setup;pthread_create(&setup,0,setup_thread,0);
 unsigned long leds;pthread_create(&leds,0,led_thread,0);
 const char ready[]="RX3 control adapter ready\n";write(2,ready,sizeof(ready)-1);
 struct command c;unsigned have=0;
 for(;;){int n=read(fd,(char*)&c+have,sizeof(c)-have);if(n<=0){sleep(1);continue;}have+=n;if(have<sizeof(c))continue;have=0;
  if(c.key==0xFFFF){query_state();continue;}
  if(c.key==0xFFFE){apply_quantize();continue;}
  /* 0xFFFC is handled before the range check below, which rejects channel 3 and 4 -- and channel
     3/4 is exactly what the two extra decks are. */
  /* VINYL: the firmware has no UiKey_Vinyl handler (the keycode is shared with the CDJs). On the
     RX3 vinyl mode is a MY SETTINGS option, set by UiSetVinylOnOff(deck,on) @ 0xfe1c8 -- the same
     setter TotalMySet_UtilityPac_Unpac calls. So the key is handled here, in process, and the
     toggle state is published in ui_state.vinyl_on (offset 52: magic4+level24+pressed4+hpcue4+
     cursor12+xfader4) for the touch button's lit state. */
  if(c.key==0x4104&&c.operation==0&&(c.channel==1||c.channel==2)){
   /* Toggle from the firmware's REAL state, not from a private copy. The private copy started
      at "off" on every player start while the firmware restores vinyl mode from its settings
      (normally ON), so the first press asked for the state it was already in -- the button
      "did nothing" and its lights were inverted until the next press. */
   int on=!vinyl_get(c.channel-1);
   ((void(*)(int,int))0xfe1c8)(c.channel-1,on);
   vinyl_publish();
   char l[64],*e=l;const char *t="RX3 vinyl deck";while(*t)*e++=*t++;*e++='0'+c.channel;
   const char *u=on?" on\n":" off\n";while(*u)*e++=*u++;write(2,l,e-l);
   continue;
  }
  if(c.key==0xFFFC){char l[128],*e=l;*e++='\n';d34_trim(c.channel,c.analog,l,&e);*e++='\n';write(2,l,e-l);continue;}
  if(c.key>=0xFFF7&&c.key<=0xFFF9){char l[192],*e=l;*e++='\n';
   d34_transport(c.channel,c.key==0xFFF9?0:(c.key==0xFFF7?1:2),c.operation,c.analog,l,&e);
   *e++='\n';write(2,l,e-l);continue;}
  if(c.key<0||c.key>65535||c.operation<0||c.operation>15||c.channel<0||c.channel>4)continue;
  {void *root=*(void *volatile *)0x026867c0;if(root){void*m=*(void **)((char*)root+0x64);if(m)manager=m;}} /* RACEFIX */
 sendkey(manager,c.key,c.operation,c.channel,c.value,c.analog,c.extra);
 }
 return 0;
}
__attribute__((constructor))static void start_control(void){
 if(!program_invocation_short_name||strcmp(program_invocation_short_name,"rbp-pi"))return;
 unsigned long thread;pthread_create(&thread,0,control_thread,0);
}
