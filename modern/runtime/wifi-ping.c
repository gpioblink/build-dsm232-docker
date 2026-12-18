// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/if.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "wifi-ping.h"
#include "wifi-gateway.h"
#define PING_BYTES 64
struct cnc_wifi_ping {
 pthread_mutex_t lifecycle,state;
 pthread_t thread;
 int wake[2],stopped,joined;
 char interface[IF_NAMESIZE],address[INET_ADDRSTRLEN];
 unsigned int interval,timeout;
 struct cnc_wifi_ping_stats stats;
};
static _Atomic uint32_t ping_sequence;
static int ping_now(uint64_t *now)
{
 struct timespec time;if(clock_gettime(CLOCK_MONOTONIC,&time))return -1;
 *now=(uint64_t)time.tv_sec*1000000000+time.tv_nsec;return 0;
}
static uint16_t ping_sum(const unsigned char *bytes,size_t length)
{
 uint32_t sum=0;
 while(length>1){sum+=((uint32_t)bytes[0]<<8)|bytes[1];bytes+=2;length-=2;}
 if(length)sum+=(uint32_t)bytes[0]<<8;
 while(sum>>16)sum=(sum&0xffff)+(sum>>16);
 return (uint16_t)~sum;
}
static void ping_put64(unsigned char *bytes,uint64_t value)
{for(unsigned int i=0;i<8;i++)bytes[i]=(unsigned char)(value>>(56-i*8));}
static int ping_address(const char *text,struct in_addr *address)
{
 if(!text||inet_pton(AF_INET,text,address)!=1){errno=EINVAL;return -1;}
 uint32_t value=ntohl(address->s_addr);
 if(!value||(value>>28)>=14){errno=EINVAL;return -1;}return 0;
}
static int ping_interface(const char *interface)
{
 if(interface&&(!*interface||strnlen(interface,IF_NAMESIZE)>=IF_NAMESIZE)){errno=EINVAL;return -1;}return 0;
}
static int ping_wait(int fd,short events,int wake,uint64_t deadline)
{
 for(;;) {
  uint64_t now;struct pollfd descriptors[2]={{fd,events,0},{wake,POLLIN,0}};int result;
  if(ping_now(&now))return -1;
  if(now>=deadline){errno=ETIMEDOUT;return -1;}
  result=poll(descriptors,2,(int)((deadline-now+999999)/1000000));
  if(result<0&&errno==EINTR)continue;
  if(result<0)return -1;
  if(!result){errno=ETIMEDOUT;return -1;}
  if(descriptors[1].revents){errno=ECANCELED;return -1;}
  if(descriptors[0].revents&events)return 0;
  if(descriptors[0].revents){errno=EIO;return -1;}
 }
}
static int ping_reply(const unsigned char *bytes,size_t length,const struct sockaddr_in *sender,
 const struct in_addr *target,const unsigned char *request)
{
 if(length<20||bytes[0]>>4!=4)return 0;
 size_t header=(bytes[0]&15)*4;
 if(header<20||header>length)return 0;
 size_t total=((size_t)bytes[2]<<8)|bytes[3];
 if(total>length||total!=header+PING_BYTES||bytes[9]!=IPPROTO_ICMP||
    (bytes[6]&0xbf)||bytes[7]||ping_sum(bytes,header))return 0;
 if(sender->sin_family!=AF_INET||sender->sin_addr.s_addr!=target->s_addr||memcmp(bytes+12,target,4))return 0;
 const unsigned char *icmp=bytes+header;
 if(icmp[0]!=ICMP_ECHOREPLY||icmp[1]||ping_sum(icmp,PING_BYTES)||memcmp(icmp+4,request+4,PING_BYTES-4))return 0;
 return 1;
}
static int ping_echo(const char *interface,const char *address,unsigned int timeout,int wake,struct cnc_wifi_ping_result *result)
{
 unsigned char transmit[PING_BYTES]={0},receive[256];
 struct sockaddr_in target={.sin_family=AF_INET};
 uint64_t start,now,deadline;int fd=-1,ret=-1,error;uint32_t sequence;
 memset(result,0,sizeof(*result));
 if(!timeout||timeout>30000||ping_interface(interface)||ping_address(address,&target.sin_addr)){errno=EINVAL;return -1;}
 if(ping_now(&start))return -1;
 deadline=start+(uint64_t)timeout*1000000;
 sequence=atomic_fetch_add(&ping_sequence,1)+1;
 /* The full process/sequence/timestamp in the echoed payload also protects
  * the 16-bit ICMP ID/sequence from accepting an earlier round's reply. */
 transmit[0]=ICMP_ECHO;
 uint16_t id=(uint16_t)getpid();transmit[4]=(unsigned char)(id>>8);transmit[5]=(unsigned char)id;
 transmit[6]=(unsigned char)(sequence>>8);transmit[7]=(unsigned char)sequence;
 memcpy(transmit+8,"CNCping1",8);ping_put64(transmit+16,((uint64_t)(uint32_t)getpid()<<32)|sequence);ping_put64(transmit+24,start);
 for(unsigned int i=32;i<PING_BYTES;i++)transmit[i]=(unsigned char)i;
 uint16_t sum=ping_sum(transmit,sizeof(transmit));transmit[2]=(unsigned char)(sum>>8);transmit[3]=(unsigned char)sum;
 fd=socket(AF_INET,SOCK_RAW|SOCK_NONBLOCK|SOCK_CLOEXEC,IPPROTO_ICMP);if(fd<0)return -1;
 if(interface&&setsockopt(fd,SOL_SOCKET,SO_BINDTODEVICE,interface,(socklen_t)strlen(interface)+1))goto out;
 if(wake>=0) {
  struct pollfd descriptor={wake,POLLIN,0};int ready=poll(&descriptor,1,0);
  if(ready<0)goto out;
  if(ready){errno=ECANCELED;goto out;}
 }
 /* A failed send does not enter a retry loop. The worker waits its regular
  * interval before another fresh attempt, even for persistent EAGAIN. */
 ssize_t sent=sendto(fd,transmit,sizeof(transmit),MSG_DONTWAIT|MSG_NOSIGNAL,(struct sockaddr *)&target,sizeof(target));
 if(sent!=(ssize_t)sizeof(transmit)){if(sent>=0)errno=EIO;goto out;}
 result->sent=1;
 for(;;) {
  struct sockaddr_in sender={0};struct iovec vector={receive,sizeof(receive)};
  struct msghdr message={.msg_name=&sender,.msg_namelen=sizeof(sender),.msg_iov=&vector,.msg_iovlen=1};
  if(ping_wait(fd,POLLIN,wake,deadline))goto out;
  ssize_t count=recvmsg(fd,&message,MSG_DONTWAIT|MSG_TRUNC);
  if(count<0&&(errno==EINTR||errno==EAGAIN))continue;
  if(count<0)goto out;
  if(!(message.msg_flags&MSG_TRUNC)&&(size_t)count<=sizeof(receive)&&message.msg_namelen==sizeof(sender)&&
     ping_reply(receive,(size_t)count,&sender,&target.sin_addr,transmit)) {
   if(ping_now(&now))goto out;
   if(now<start){errno=EIO;goto out;}
   if(now>=deadline){errno=ETIMEDOUT;goto out;}
   result->elapsed_us=(now-start)/1000;ret=0;break;
  }
  if(result->ignored<UINT_MAX)result->ignored++;
 }
out:
 error=errno;close(fd);errno=error;return ret;
}
int cnc_wifi_ping_probe(const char *interface,const char *address,unsigned int timeout,struct cnc_wifi_ping_result *result)
{
 int ret,error,previous;if(!result){errno=EINVAL;return -1;}
 error=pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous);if(error){errno=error;return -1;}
 ret=ping_echo(interface,address,timeout,-1,result);error=errno;
 pthread_setcancelstate(previous,NULL);if(previous==PTHREAD_CANCEL_ENABLE)pthread_testcancel();errno=error;return ret;
}
static int ping_stopped(struct cnc_wifi_ping *control)
{pthread_mutex_lock(&control->state);int stopped=control->stopped;pthread_mutex_unlock(&control->state);return stopped;}
static void *ping_worker(void *argument)
{
 struct cnc_wifi_ping *control=argument;int unused;
 pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&unused);
 while(!ping_stopped(control)) {
  struct cnc_wifi_ping_result result={0};char gateway[INET_ADDRSTRLEN]={0};int ret,error;
  const char *address=control->address;
  if(!*address) {
   ret=cnc_wifi_gateway(control->interface,gateway,sizeof(gateway));
   address=*gateway?gateway:"205.171.76.135";
  } else ret=0;
  if(!ret&&!ping_stopped(control))ret=ping_echo(control->interface,address,control->timeout,control->wake[0],&result);
  else if(!ret){errno=ECANCELED;ret=-1;}
  error=ret?errno:0;
  pthread_mutex_lock(&control->state);
  control->stats.probes++;control->stats.sent+=result.sent;control->stats.ignored+=result.ignored;
  if(!ret)control->stats.replies++;
  else if(error==ECANCELED)control->stats.cancelled++;
  else control->stats.failures++;
  control->stats.last_error=error;
  pthread_mutex_unlock(&control->state);
  if(error==ECANCELED||ping_stopped(control))break;
  uint64_t now;
  if(ping_now(&now))break;
  /* Only the wake descriptor is active; a timeout completes this interval. */
  if(ping_wait(-1,0,control->wake[0],now+(uint64_t)control->interval*1000000)&&errno!=ETIMEDOUT)break;
 }
 return NULL;
}
int cnc_wifi_ping_open(struct cnc_wifi_ping **result,const char *interface,const char *address,unsigned int interval,unsigned int timeout)
{
 struct in_addr parsed;struct cnc_wifi_ping *control;int error;
 if(result)*result=NULL;
 if(!result||!interface||ping_interface(interface)||!interval||interval>600000||!timeout||timeout>30000||
    (address&&ping_address(address,&parsed))){errno=EINVAL;return -1;}
 control=calloc(1,sizeof(*control));if(!control)return -1;
 control->wake[0]=control->wake[1]=-1;strcpy(control->interface,interface);if(address)strcpy(control->address,address);
 control->interval=interval;control->timeout=timeout;
 error=pthread_mutex_init(&control->state,NULL);if(error)goto free;
 error=pthread_mutex_init(&control->lifecycle,NULL);if(error)goto state;
 if(pipe2(control->wake,O_NONBLOCK|O_CLOEXEC)){error=errno;goto lifecycle;}
 error=pthread_create(&control->thread,NULL,ping_worker,control);if(error)goto pipe;
 *result=control;return 0;
pipe:close(control->wake[0]);close(control->wake[1]);
lifecycle:pthread_mutex_destroy(&control->lifecycle);
state:pthread_mutex_destroy(&control->state);
free:free(control);errno=error;return -1;
}
int cnc_wifi_ping_stats(struct cnc_wifi_ping *control,struct cnc_wifi_ping_stats *result)
{
 if(!control||!result){errno=EINVAL;return -1;}
 pthread_mutex_lock(&control->state);*result=control->stats;pthread_mutex_unlock(&control->state);return 0;
}
int cnc_wifi_ping_stop(struct cnc_wifi_ping *control)
{
 int previous,error=0;if(!control)return 0;
 pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous);pthread_mutex_lock(&control->lifecycle);
 if(!control->joined && pthread_equal(pthread_self(),control->thread))error=EDEADLK;
 else if(!control->joined) {
  unsigned char wake=1;pthread_mutex_lock(&control->state);control->stopped=1;pthread_mutex_unlock(&control->state);
  ssize_t count;do {count=write(control->wake[1],&wake,1);}while(count<0&&errno==EINTR);
  if(count<0&&errno!=EAGAIN)error=errno;
  else if(count!=1&&count>=0)error=EIO;
  if(!error){error=pthread_join(control->thread,NULL);if(!error)control->joined=1;}
 }
 pthread_mutex_unlock(&control->lifecycle);pthread_setcancelstate(previous,NULL);
 if(error){errno=error;return -1;}return 0;
}
int cnc_wifi_ping_destroy(struct cnc_wifi_ping *control)
{
 if(!control)return 0;
 int previous,error=0;pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&previous);
 if(cnc_wifi_ping_stop(control))error=errno;
 else {
  close(control->wake[0]);close(control->wake[1]);pthread_mutex_destroy(&control->state);pthread_mutex_destroy(&control->lifecycle);free(control);
 }
 pthread_setcancelstate(previous,NULL);if(error){errno=error;return -1;}return 0;
}
