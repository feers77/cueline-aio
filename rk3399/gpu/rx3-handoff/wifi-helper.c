/* wifi-helper.c -- the Linux side of the WI-FI panel (wifi_panel.h).
 *
 * Runs as root beside the watchdog. Keeps the status half of WIFI_SHM fresh (connection, address,
 * visible networks) and executes the commands the touch bridge posts there: scan, connect,
 * forget, disconnect -- all through nmcli, so every network it joins is a normal NetworkManager
 * profile that reconnects by itself at the next boot. It is the only process that waits on the
 * network; the touch bridge and the presenter never do.
 *
 *   gcc -O2 -Wall -o wifi-helper wifi-helper.c
 *
 * nmcli is run with fork/execvp and an argument vector, never through a shell: network names and
 * passwords are whatever someone typed or broadcast.
 * RX3_WIFI_IF names the interface (default wlan0).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <poll.h>
#include <time.h>
#include <errno.h>
#include <sys/wait.h>
#include "pi-controls.h"
#include "wifi_panel.h"

static const char *IFN="wlan0";
static double now_s(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec+t.tv_nsec/1e9; }

/* run argv, capture stdout+stderr (truncated to cap), kill it after `timeout` seconds;
 * returns the exit status, or -1 */
static int run(char *const argv[],char *out,size_t cap,int timeout){
 int p[2]; if(out&&cap) out[0]=0;
 if(pipe(p)) return -1;
 pid_t pid=fork();
 if(pid<0){ close(p[0]); close(p[1]); return -1; }
 if(!pid){
  dup2(p[1],1); dup2(p[1],2); close(p[0]); close(p[1]);
  int n=open("/dev/null",O_RDONLY); if(n>=0) dup2(n,0);
  setenv("LC_ALL","C",1);
  execvp(argv[0],argv); _exit(127);
 }
 close(p[1]);
 size_t n=0; double end=now_s()+timeout; int killed=0;
 for(;;){
  double left=end-now_s();
  if(left<=0){ if(!killed){ kill(pid,SIGKILL); killed=1; } break; }
  struct pollfd f={p[0],POLLIN,0};
  int r=poll(&f,1,(int)(left*1000)+1);
  if(r<0&&errno==EINTR) continue;
  if(r<=0) continue;
  char b[512]; ssize_t k=read(p[0],b,sizeof b);
  if(k<=0) break;
  if(out) for(ssize_t i=0;i<k&&n+1<cap;i++) out[n++]=b[i];
 }
 if(out&&cap) out[n]=0;
 close(p[0]);
 int st=0; waitpid(pid,&st,0);
 return (!killed&&WIFEXITED(st))?WEXITSTATUS(st):-1;
}
/* one line of `nmcli -t` output -> fields. ':' separates, '\' escapes the next character. */
static int fields(char *line,char *f[],int max){
 int n=0; char *w=line; f[n++]=w;
 for(char *r=line;*r;r++){
  if(*r=='\\'&&r[1]){ *w++=*++r; continue; }
  if(*r==':'&&n<max){ *w++=0; f[n++]=w; continue; }
  *w++=*r;
 }
 *w=0; return n;
}
static void setmsg(struct wifi_shm *s,int result,const char *fmt,const char *a){
 char m[sizeof s->msg]; snprintf(m,sizeof m,fmt,a);
 memset(s->msg,0,sizeof s->msg); memcpy(s->msg,m,strlen(m)); s->result=(uint8_t)result; s->st_gen++;
}

static char saved[32][33]; static int nsaved;
static int is_saved(const char *ssid){ for(int i=0;i<nsaved;i++) if(!strcmp(saved[i],ssid)) return 1; return 0; }
static void read_saved(void){
 static char out[8192]; char *a[]={"nmcli","-t","-f","NAME,TYPE","con","show",0};
 if(run(a,out,sizeof out,10)!=0) return;
 nsaved=0;
 for(char *l=strtok(out,"\n");l&&nsaved<32;l=strtok(0,"\n")){
  char *f[2]; if(fields(l,f,2)<2||strcmp(f[1],"802-11-wireless")) continue;
  snprintf(saved[nsaved++],33,"%s",f[0]);
 }
}
static void read_status(struct wifi_shm *s){
 static char out[4096]; char *a[]={"nmcli","-t","-f","GENERAL.STATE,GENERAL.CONNECTION,IP4.ADDRESS","dev","show",(char*)IFN,0};
 char cur[33]="",ip[24]=""; int con=0;
 if(run(a,out,sizeof out,10)==0){
  for(char *l=strtok(out,"\n");l;l=strtok(0,"\n")){
   char *f[2]; if(fields(l,f,2)<2) continue;
   if(!strcmp(f[0],"GENERAL.STATE")) con=(atoi(f[1])==100);
   if(!strcmp(f[0],"GENERAL.CONNECTION")) snprintf(cur,sizeof cur,"%s",f[1]);
   if(!strncmp(f[0],"IP4.ADDRESS",11)&&!ip[0]){ snprintf(ip,sizeof ip,"%s",f[1]); char *sl=strchr(ip,'/'); if(sl) *sl=0; }
  }
 }
 if(!con){ cur[0]=0; ip[0]=0; }
 if(con!=s->connected||strncmp(cur,s->cur,32)||strncmp(ip,s->ip,23)){
  memset(s->cur,0,sizeof s->cur); memset(s->ip,0,sizeof s->ip);
  strncpy(s->cur,cur,32); strncpy(s->ip,ip,23); s->connected=(uint8_t)con; s->st_gen++;
 }
}
static int netcmp(const void *a,const void *b){
 const struct wifi_net *x=a,*y=b;
 if(x->inuse!=y->inuse) return y->inuse-x->inuse;
 if(x->saved!=y->saved) return y->saved-x->saved;
 return (int)y->signal-(int)x->signal;
}
static void read_list(struct wifi_shm *s,int rescan){
 static char out[32768];
 char *a[]={"nmcli","-t","-f","IN-USE,SIGNAL,SECURITY,SSID","dev","wifi","list","ifname",(char*)IFN,"--rescan",rescan?"yes":"no",0};
 if(run(a,out,sizeof out,25)!=0) return;
 read_saved();
 struct wifi_net net[WIFI_MAXNET]; int n=0; memset(net,0,sizeof net);
 for(char *l=strtok(out,"\n");l;l=strtok(0,"\n")){
  char *f[4]; if(fields(l,f,4)<4||!f[3][0]) continue;            /* hidden networks have no name */
  if(strlen(f[3])>32) continue;
  int sig=atoi(f[1]),k;
  for(k=0;k<n;k++) if(!strcmp(net[k].ssid,f[3])) break;          /* one row per name: several access points */
  if(k==n){ if(n>=WIFI_MAXNET) continue; n++; strcpy(net[k].ssid,f[3]); }
  if(sig>net[k].signal) net[k].signal=(uint8_t)(sig>100?100:sig);
  if(f[0][0]=='*') net[k].inuse=1;
  net[k].secured=(f[2][0]&&strcmp(f[2],"--"))?1:0;
  net[k].saved=(uint8_t)is_saved(f[3]);
 }
 qsort(net,(size_t)n,sizeof net[0],netcmp);
 if(n!=s->nnet||memcmp(net,s->net,sizeof net)){ memcpy(s->net,net,sizeof net); s->nnet=(uint8_t)n; if(s->top>=n) s->top=0; s->st_gen++; }
}

static void do_cmd(struct wifi_shm *s,uint32_t cmd,char *ssid,char *pw){
 static char out[2048];
 s->busy=1;
 if(cmd==WCMD_SCAN){
  setmsg(s,0,"Searching for networks...","");
  read_list(s,1); setmsg(s,0,"%s","");
 } else if(cmd==WCMD_CONNECT){
  int was=is_saved(ssid),rc;
  setmsg(s,0,"Connecting to %.40s ...",ssid);
  if(was){ char *a[]={"nmcli","-w","30","con","up","id",ssid,"ifname",(char*)IFN,0}; rc=run(a,out,sizeof out,40); }
  else if(pw[0]){ char *a[]={"nmcli","-w","30","dev","wifi","connect",ssid,"password",pw,"ifname",(char*)IFN,0}; rc=run(a,out,sizeof out,40); }
  else { char *a[]={"nmcli","-w","30","dev","wifi","connect",ssid,"ifname",(char*)IFN,0}; rc=run(a,out,sizeof out,40); }
  if(rc==0){
   /* reconnect by itself from now on, and no power saving: the link is how the deck is reached */
   char *m[]={"nmcli","con","modify","id",ssid,"connection.autoconnect","yes","802-11-wireless.powersave","2",0};
   run(m,0,0,10);
   setmsg(s,1,"Connected to %.40s. It will reconnect by itself from now on.",ssid);
  } else {
   fprintf(stderr,"wifi-helper: connect failed (rc %d): %.300s\n",rc,out);
   /* a first attempt that failed leaves a profile with the wrong password behind: remove it, or
    * the next CONNECT would reuse it instead of asking again */
   if(!was){ char *d[]={"nmcli","con","delete","id",ssid,0}; run(d,0,0,10); }
   const char *why="Could not connect to %.40s.";
   if(strstr(out,"ecrets")||strstr(out,"assword")||strstr(out,"802-1")) why= was?"Could not connect to %.40s: stored password rejected. FORGET it and try again.":"Wrong password for %.40s.";
   else if(strstr(out,"No network with SSID")) why="%.40s is no longer in range.";
   else if(rc==-1) why="Connecting to %.40s took too long.";
   setmsg(s,2,why,ssid);
   { char *u[]={"nmcli","-w","15","dev","connect",(char*)IFN,0}; run(u,0,0,20); }   /* back to a known network, if any */
  }
 } else if(cmd==WCMD_FORGET){
  char *d[]={"nmcli","con","delete","id",ssid,0};
  if(run(d,out,sizeof out,10)==0) setmsg(s,1,"Forgot %.40s.",ssid); else setmsg(s,2,"Could not forget %.40s.",ssid);
 } else if(cmd==WCMD_DISCONNECT){
  char *d[]={"nmcli","dev","disconnect",(char*)IFN,0};
  if(run(d,out,sizeof out,15)==0) setmsg(s,1,"Disconnected.%s",""); else setmsg(s,2,"Could not disconnect.%s","");
 }
 if(pw) memset(pw,0,strlen(pw));
 memset(s->cmd_pw,0,sizeof s->cmd_pw);
 read_status(s);
 if(cmd!=WCMD_SCAN) read_list(s,0);
 s->busy=0; s->st_gen++;
}

int main(void){
 if(getenv("RX3_WIFI_IF")&&*getenv("RX3_WIFI_IF")) IFN=getenv("RX3_WIFI_IF");
 signal(SIGPIPE,SIG_IGN);
 struct wifi_shm *s=wifi_map();
 if(!s){ perror("wifi-helper: " WIFI_SHM); return 1; }
 s->busy=0; s->cmd_ack=s->cmd_seq; memset(s->msg,0,sizeof s->msg); s->result=0;
 fprintf(stderr,"wifi-helper: interface %s\n",IFN);
 double t_status=0,t_list=0;
 read_saved();
 for(;;){
  s->alive++;
  uint32_t seq=s->cmd_seq;
  if(seq!=s->cmd_ack){
   char ssid[33],pw[WIFI_PWMAX+1]; memcpy(ssid,s->cmd_ssid,33); ssid[32]=0; memcpy(pw,s->cmd_pw,sizeof pw); pw[WIFI_PWMAX]=0;
   uint32_t cmd=s->cmd;
   fprintf(stderr,"wifi-helper: command %u \"%s\"\n",cmd,ssid);
   do_cmd(s,cmd,ssid,pw);
   s->cmd_ack=seq; t_status=t_list=now_s();
  }
  double t=now_s();
  /* closed: only the button's light needs it, every 10 s; open: every 3 s, the list every 8 s
   * from NetworkManager's own cache (no radio scan unless SCAN is pressed) */
  if(t-t_status>(s->open?3.0:10.0)){ t_status=t; read_status(s); }
  if(s->open&&t-t_list>8.0){ t_list=t; read_list(s,0); }
  usleep(150000);
 }
}
