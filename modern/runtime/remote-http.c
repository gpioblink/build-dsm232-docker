// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef RUN
#define RUN "/run/"
#define PAGE "/usr/share/remote.html"
#define PORT 80
#endif
static char pin[7];
static void reply(int fd,int code,const char *kind,const char *body)
{
    dprintf(fd,"HTTP/1.1 %d %s\r\nConnection: close\r\nCache-Control: no-store\r\n"
        "X-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff\r\n"
        "Content-Security-Policy: default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'\r\n"
        "Referrer-Policy: no-referrer\r\nContent-Type: %s; charset=utf-8\r\n"
        "Content-Length: %zu\r\n\r\n",code,code==200?"OK":"Error",kind,strlen(body));
    for(size_t left=strlen(body);left;){
        ssize_t n=write(fd,body,left);
        if(n<=0)break;
        body+=n;left-=n;
    }
}
static char *load(const char *path)
{
    FILE *f=fopen(path,"r");
    if(!f)return NULL;
    char *s=calloc(1,262145);
    if(s && (!fread(s,1,262144,f)||ferror(f)||!feof(f))){free(s);s=NULL;}
    fclose(f);return s;
}
static int decode(char *s)
{
    char *p=s;
    while(*s){
        unsigned char c=*s++;
        if(c=='%'){
            if(!isxdigit((unsigned char)s[0])||!isxdigit((unsigned char)s[1]))return 0;
            char h[]={s[0],s[1],0};
            c=strtol(h,NULL,16);s+=2;
        }else if(c=='+')c=' ';
        if(c<32||c==127)return 0;
        *p++=c;
    }
    *p=0;return 1;
}
static int action(const char *s)
{
    return s && (!strcmp(s,"play")||!strcmp(s,"pause")||!strcmp(s,"next")||
        !strcmp(s,"prev")||!strcmp(s,"toggle")||!strcmp(s,"stop")||
        !strcmp(s,"restart")||!strcmp(s,"display"));
}
static int valid(const char *s)
{
    if(action(s))return 1;
    if(!strncmp(s,"select ",7))return s[7] && strlen(s+7)<=4 && strspn(s+7,"0123456789")==strlen(s+7);
    char copy[96];
    if(strlen(s)>=sizeof copy||strncmp(s,"config ",7))return 0;
    char *p=strcpy(copy,s+7);
    for(int i=0;i<4;i++)if(!action(strsep(&p," ")))return 0;
    return p && (!strcmp(p,"on")||!strcmp(p,"off")||!strcmp(p,"auto"));
}
static void hexline(FILE *f,const char *s)
{
    while(*s)fprintf(f,"%02x",(unsigned char)*s++);
    fputc('\n',f);
}
static int wifi(const char *mode,const char *ssid,const char *key,const char *security)
{
    int sta=!strcmp(mode,"sta");
    if(!sta && strcmp(mode,"ap"))return 400;
    if(sta){
        size_t n=strlen(key);
        int hex=strspn(key,"0123456789ABCDEFabcdef")==n;
        if(!*ssid||strlen(ssid)>32)return 400;
        if(!strcmp(security,"wpa2")){
            if(n<8||n>64||(n==64&&!hex))return 400;
        }else if(!strcmp(security,"wep")){
            if(n!=5&&n!=13&&!(hex&&(n==10||n==26)))return 400;
        }else if(strcmp(security,"open")||n)return 400;
    }
    if(!access(RUN "wifi.request",F_OK))return 409;
    FILE *f=fopen(RUN "wifi.tmp","w");
    if(!f)return 503;
    fprintf(f,"%s\n",mode);
    hexline(f,sta?ssid:"");hexline(f,sta?key:"");fprintf(f,"%s\n",sta?security:"open");
    if(fclose(f)||rename(RUN "wifi.tmp",RUN "wifi.request"))return 503;
    return 200;
}
static int authorized(const char *value)
{
    static time_t until;
    static int failures;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC,&now);
    if(now.tv_sec<until)return 429;
    if(strcmp(value,pin)){
        if(++failures>=6){until=now.tv_sec+30;failures=0;}
        return 403;
    }
    failures=0;
    return 200;
}
static int control(char *body)
{
    const char *cmd="",*code="",*mode="",*ssid="",*key="",*security="";
    while(body){
        char *v=strsep(&body,"&"),*name=strsep(&v,"=");
        if(!v||!decode(v))return 400;
        if(!strcmp(name,"pin"))code=v;
        if(!strcmp(name,"cmd"))cmd=v;
        if(!strcmp(name,"mode"))mode=v;
        if(!strcmp(name,"ssid"))ssid=v;
        if(!strcmp(name,"key"))key=v;
        if(!strcmp(name,"security"))security=v;
    }
    int rc=authorized(code);
    if(rc!=200)return rc;
    if(!strcmp(cmd,"wifi"))return wifi(mode,ssid,key,security);
    if(!valid(cmd))return 400;
    int out=open(RUN "media.cmd",O_WRONLY|O_NONBLOCK);
    if(out<0)return 503;
    char line[100];
    int n=snprintf(line,sizeof line,"%s\n",cmd);
    int ok=write(out,line,n)==n;
    close(out);return ok?200:503;
}
static void serve(int fd)
{
    char buf[8192]={0},*body=NULL,*code="";
    size_t used=0,len=0;
    while(!body){
        ssize_t n=read(fd,buf+used,sizeof buf-used-1);
        if(n<=0)return;
        used+=n;body=strstr(buf,"\r\n\r\n");
    }
    *body=0;body+=4;
    char *pos=buf,*line=strsep(&pos,"\r");
    while(pos){
        char *h=strsep(&pos,"\r");
        if(*h=='\n')h++;
        if(!strncasecmp(h,"Content-Length:",15))len=strtoul(h+15,NULL,10);
        if(!strncasecmp(h,"X-Media-Pin:",12)){code=h+12;while(*code==' ')code++;}
    }
    int rc=400;
    if(!strncmp(line,"GET /status ",12)){
        rc=authorized(code);
        if(rc==200){
            char *a=load(RUN "media.json"),*b=load(RUN "wifi.json"),*json=NULL;
            if(asprintf(&json,"{\"player\":%s,\"wifi\":%s}",a?a:"{}",b?b:"{}")>0)
                reply(fd,200,"application/json",json);
            free(a);free(b);free(json);return;
        }
    }else if(!strncmp(line,"GET /",5)){
        char *page=load(PAGE);
        if(page){reply(fd,200,"text/html",page);free(page);}
        return;
    }else if(!strncmp(line,"POST /control ",14)&&len>0&&len<=1024&&body-buf+len<sizeof buf){
        while(used<(size_t)(body-buf)+len){
            ssize_t n=read(fd,buf+used,sizeof buf-used-1);
            if(n<=0)return;
            used+=n;
        }
        body[len]=0;rc=control(body);
    }
    reply(fd,rc,"application/json",rc==200?"{\"ok\":true}":"{\"ok\":false}");
}
static void timeout(int sig){(void)sig;}
int main(void)
{
    unsigned seed;
    umask(077);
    if(getrandom(&seed,sizeof seed,0)!=sizeof seed)return 1;
    snprintf(pin,sizeof pin,"%06u",seed%1000000);
    int s=socket(AF_INET,SOCK_STREAM,0),one=1;
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(PORT)};
    setsockopt(s,SOL_SOCKET,SO_REUSEADDR,&one,sizeof one);
    if(bind(s,(void *)&addr,sizeof addr)||listen(s,12))return 1;
    FILE *f=fopen(RUN "media.pin.tmp","w");
    if(!f)return 1;
    fprintf(f,"%s\n",pin);
    if(fclose(f)||rename(RUN "media.pin.tmp",RUN "media.pin"))return 1;
    signal(SIGPIPE,SIG_IGN);
    struct sigaction sa={.sa_handler=timeout};
    sigaction(SIGALRM,&sa,NULL);
    for(;;){
        int fd=accept(s,NULL,NULL);
        if(fd<0)continue;
        alarm(3);serve(fd);alarm(0);close(fd);
    }
}
