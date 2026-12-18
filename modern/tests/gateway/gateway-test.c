// SPDX-License-Identifier: GPL-2.0-only
/* Production parser/transport with explicit netlink-address and syscall faults.
 * Real datagram sockets, poll, deadlines, cancellation and descriptor cleanup. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#define CNC_GATEWAY_TIMEOUT_MS 80
struct datagram {unsigned char *bytes;size_t length;};
static struct datagram plan[64];
static int packets,peer=-1,query_fd=-1,injected,calls,spoof,truncated_reply,short_send,send_again,read_again,interrupt_wait;
static uint32_t sequence;
static pthread_mutex_t wait_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wait_changed=PTHREAD_COND_INITIALIZER;
static int read_waiting;
static int failure(void) {if(injected&&++calls==injected){errno=EIO;return 1;}return 0;}
static unsigned int test_index(const char *interface) {if(!strcmp(interface,"missing")){errno=ENODEV;return 0;}assert(!strcmp(interface,"wlan0"));return 7;}
static int test_socket(int domain,int type,int protocol)
{
 assert(domain==AF_NETLINK&&type==(SOCK_RAW|SOCK_NONBLOCK|SOCK_CLOEXEC)&&protocol==NETLINK_ROUTE);
 if(failure())return -1;
 int pair[2];assert(!socketpair(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0,pair));query_fd=pair[0];peer=pair[1];return query_fd;
}
static int test_bind(int fd,const struct sockaddr *address,socklen_t length)
{
 const struct sockaddr_nl *local=(const struct sockaddr_nl *)address;
 assert(fd==query_fd&&length==sizeof(*local)&&local->nl_family==AF_NETLINK&&!local->nl_pid&&!local->nl_groups);return failure()?-1:0;
}
static int test_name(int fd,struct sockaddr *address,socklen_t *length)
{
 assert(fd==query_fd&&*length==sizeof(struct sockaddr_nl));if(failure())return -1;
 struct sockaddr_nl local={.nl_family=AF_NETLINK,.nl_pid=424242};memcpy(address,&local,sizeof(local));return 0;
}
static int test_connect(int fd,const struct sockaddr *address,socklen_t length)
{
 const struct sockaddr_nl *kernel=(const struct sockaddr_nl *)address;
 assert(fd==query_fd&&length==sizeof(*kernel)&&kernel->nl_family==AF_NETLINK&&!kernel->nl_pid&&!kernel->nl_groups);return failure()?-1:0;
}
static int test_poll(struct pollfd *fds,nfds_t number,int timeout)
{
 assert(number==1&&fds->fd==query_fd&&timeout>0&&timeout<=CNC_GATEWAY_TIMEOUT_MS);
 if(failure())return -1;
 if(interrupt_wait){interrupt_wait=0;errno=EINTR;return -1;}
 if(fds->events&POLLIN){pthread_mutex_lock(&wait_lock);read_waiting=1;pthread_cond_broadcast(&wait_changed);pthread_mutex_unlock(&wait_lock);}
 return poll(fds,number,timeout);
}
static ssize_t test_send(int fd,const void *buffer,size_t length,int flags)
{
 struct {struct nlmsghdr header;struct rtmsg route;} request;
 assert(fd==query_fd&&length==sizeof(request)&&flags==(MSG_DONTWAIT|MSG_NOSIGNAL));memcpy(&request,buffer,length);
 assert(request.header.nlmsg_len==length&&request.header.nlmsg_type==RTM_GETROUTE);
 assert(request.header.nlmsg_flags==(NLM_F_REQUEST|NLM_F_DUMP|NLM_F_ACK)&&request.header.nlmsg_seq&&request.header.nlmsg_pid==424242);
 assert(request.route.rtm_family==AF_INET&&request.route.rtm_table==RT_TABLE_MAIN);
 if(failure())return -1;
 if(send_again){send_again=0;errno=EAGAIN;return -1;}
 if(short_send)return length-1;
 sequence=request.header.nlmsg_seq;
 for(int i=0;i<packets;i++) {
  size_t offset=0;
  while(offset+sizeof(struct nlmsghdr)<=plan[i].length) {
   struct nlmsghdr header;memcpy(&header,plan[i].bytes+offset,sizeof(header));
   if(header.nlmsg_seq==1)header.nlmsg_seq=sequence;
   else if(header.nlmsg_seq==2)header.nlmsg_seq=sequence+1;
   header.nlmsg_pid=424242;memcpy(plan[i].bytes+offset,&header,sizeof(header));
   if(header.nlmsg_len<sizeof(header)||NLMSG_ALIGN(header.nlmsg_len)>plan[i].length-offset)break;
   offset+=NLMSG_ALIGN(header.nlmsg_len);
  }
  assert(send(peer,plan[i].bytes,plan[i].length,MSG_NOSIGNAL)==(ssize_t)plan[i].length);
 }
 return length;
}
static ssize_t test_recv(int fd,struct msghdr *message,int flags)
{
 assert(fd==query_fd&&flags==(MSG_DONTWAIT|MSG_TRUNC));if(failure())return -1;
 if(read_again){read_again=0;errno=EAGAIN;return -1;}
 struct msghdr local=*message;local.msg_name=NULL;local.msg_namelen=0;
 ssize_t count=recvmsg(fd,&local,flags);if(count<0)return count;
 struct sockaddr_nl kernel={.nl_family=AF_NETLINK};
 if(spoof==1)kernel.nl_pid=1;
 if(spoof==2)kernel.nl_groups=1;
 if(spoof==3)kernel.nl_family=AF_UNIX;
 memcpy(message->msg_name,&kernel,sizeof(kernel));message->msg_namelen=spoof==4?sizeof(kernel)-1:sizeof(kernel);
 message->msg_flags=local.msg_flags|(truncated_reply?MSG_TRUNC:0);return count;
}
#define if_nametoindex test_index
#define socket test_socket
#define bind test_bind
#define getsockname test_name
#define connect test_connect
#define poll test_poll
#define send test_send
#define recvmsg test_recv
#include "wifi-gateway.c"
#undef if_nametoindex
#undef socket
#undef bind
#undef getsockname
#undef connect
#undef poll
#undef send
#undef recvmsg
static int descriptor_count(void)
{DIR *directory=opendir("/proc/self/fd");assert(directory);int count=0;while(readdir(directory))count++;closedir(directory);return count;}
static uint64_t now_ns(void)
{struct timespec t;assert(!clock_gettime(CLOCK_MONOTONIC,&t));return (uint64_t)t.tv_sec*1000000000+t.tv_nsec;}
static void clear(void)
{
 if(peer>=0)close(peer);
 peer=query_fd=-1;
 for(int i=0;i<packets;i++)free(plan[i].bytes);
 packets=injected=calls=spoof=truncated_reply=short_send=send_again=read_again=interrupt_wait=read_waiting=0;
}
static unsigned char *append_packet(size_t length)
{
 assert(packets<64);unsigned char *bytes=calloc(1,length?length:1);assert(bytes);plan[packets++]=(struct datagram){bytes,length};return bytes;
}
static size_t attribute(unsigned char *bytes,int type,const void *data,size_t length)
{
 struct rtattr header={.rta_len=RTA_LENGTH(length),.rta_type=type};memcpy(bytes,&header,sizeof(header));memcpy(bytes+sizeof(header),data,length);return RTA_ALIGN(header.rta_len);
}
static size_t route(unsigned char *bytes,uint32_t interface,uint32_t metric,const char *address)
{
 struct nlmsghdr header={.nlmsg_type=RTM_NEWROUTE,.nlmsg_flags=NLM_F_MULTI,.nlmsg_seq=1,.nlmsg_pid=424242};
 struct rtmsg message={.rtm_family=AF_INET,.rtm_table=RT_TABLE_MAIN,.rtm_protocol=RTPROT_DHCP,.rtm_scope=RT_SCOPE_UNIVERSE,.rtm_type=RTN_UNICAST};
 size_t length=sizeof(header)+sizeof(message);memcpy(bytes+sizeof(header),&message,sizeof(message));
 length+=attribute(bytes+length,RTA_OIF,&interface,sizeof(interface));length+=attribute(bytes+length,RTA_PRIORITY,&metric,sizeof(metric));
 if(address){struct in_addr ip;assert(inet_pton(AF_INET,address,&ip)==1);length+=attribute(bytes+length,RTA_GATEWAY,&ip,sizeof(ip));}
 header.nlmsg_len=length;memcpy(bytes,&header,sizeof(header));return length;
}
static void add_route(uint32_t interface,uint32_t metric,const char *address)
{
 unsigned char bytes[128]={0};size_t size=route(bytes,interface,metric,address);memcpy(append_packet(size),bytes,size);
}
static void add_control(int type,int status,int flags)
{
 unsigned char bytes[NLMSG_SPACE(sizeof(struct nlmsgerr))]={0};
 size_t payload=type==NLMSG_ERROR?sizeof(struct nlmsgerr):sizeof(status);
 struct nlmsghdr header={.nlmsg_len=NLMSG_LENGTH(payload),.nlmsg_type=type,.nlmsg_flags=flags,.nlmsg_seq=1,.nlmsg_pid=424242};
 memcpy(bytes,&header,sizeof(header));memcpy(bytes+sizeof(header),&status,sizeof(status));memcpy(append_packet(header.nlmsg_len),bytes,header.nlmsg_len);
}
static void done(void){add_control(NLMSG_DONE,0,NLM_F_MULTI);}
static void expect(const char *interface,int error,const char *expected)
{
 int baseline=descriptor_count();char output[INET_ADDRSTRLEN]="uncommitted";errno=0;
 int result=cnc_wifi_gateway(interface,output,sizeof(output));
 if(error)assert(result==-1&&errno==error&&!output[0]);
 else assert(!result&&!strcmp(output,expected));
 if(peer>=0){close(peer);peer=-1;}
 assert(descriptor_count()==baseline);clear();
}
static struct rtmsg *last_route(void) {return (struct rtmsg *)(plan[packets-1].bytes+sizeof(struct nlmsghdr));}
static void *cancelled_query(void *unused)
{char output[16];(void)unused;cnc_wifi_gateway("wlan0",output,sizeof(output));return NULL;}
int main(void)
{
 int cases=0,baseline=descriptor_count();char output[16]="set";
 assert(cnc_wifi_gateway(NULL,NULL,16)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_gateway(NULL,output,0)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_gateway(NULL,output,15)==-1&&errno==EINVAL&&!output[0]);cases++;
 expect("",EINVAL,"");cases++;expect("1234567890123456",EINVAL,"");cases++;expect("missing",ENODEV,"");cases++;
 done();expect("wlan0",0,"");cases++;
 add_route(7,100,"192.0.2.1");done();expect("wlan0",0,"192.0.2.1");cases++;
 add_route(7,100,"192.0.2.1");add_route(8,0,"198.51.100.1");done();expect("wlan0",0,"192.0.2.1");cases++;
 add_route(7,10,"192.0.2.1");add_route(7,100,"192.0.2.99");done();expect("wlan0",0,"192.0.2.1");cases++;
 add_route(7,100,"192.0.2.99");add_route(7,10,"192.0.2.1");done();expect("wlan0",0,"192.0.2.1");cases++;
 add_route(7,100,"192.0.2.1");add_route(8,0,"198.51.100.1");done();expect(NULL,0,"198.51.100.1");cases++;
 add_route(8,0,"198.51.100.1");done();expect("wlan0",0,"");cases++;
 add_route(7,100,"192.0.2.1");add_route(7,0,NULL);done();expect("wlan0",0,"");cases++;
 for(int filter=0;filter<7;filter++) {
  add_route(7,1,"192.0.2.99");struct rtmsg *r=last_route();
  switch(filter){case 0:r->rtm_family=AF_INET6;break;case 1:r->rtm_table=RT_TABLE_LOCAL;break;case 2:r->rtm_dst_len=8;break;case 3:r->rtm_src_len=8;break;case 4:r->rtm_tos=1;break;case 5:r->rtm_type=RTN_BLACKHOLE;break;case 6:r->rtm_flags=RTM_F_CLONED;break;}
  add_route(7,100,"192.0.2.1");done();expect("wlan0",0,"192.0.2.1");cases++;
 }
 // RTA_TABLE overrides the one-byte table, as emitted for extended tables.
 unsigned char bytes[512]={0};size_t size=route(bytes,7,0,"192.0.2.1");uint32_t table=RT_TABLE_MAIN;
 ((struct rtmsg *)(bytes+sizeof(struct nlmsghdr)))->rtm_table=RT_TABLE_UNSPEC;
 size+=attribute(bytes+size,RTA_TABLE,&table,sizeof(table));((struct nlmsghdr *)bytes)->nlmsg_len=size;
 memcpy(append_packet(size),bytes,size);done();expect("wlan0",0,"192.0.2.1");cases++;
 for(int type=0;type<3;type++) {
  memset(bytes,0,sizeof(bytes));size=route(bytes,7,0,"192.0.2.1");uint32_t value=1;
  size+=attribute(bytes+size,type==0?RTA_MULTIPATH:type==1?RTA_VIA:RTA_NH_ID,&value,sizeof(value));((struct nlmsghdr *)bytes)->nlmsg_len=size;
  memcpy(append_packet(size),bytes,size);done();expect("wlan0",EOPNOTSUPP,"");cases++;
 }
 // A multi-datagram dump larger than the SDK's entire 8192-byte buffer.
 for(int batch=0;batch<4;batch++) {
  unsigned char block[24000]={0};size_t length=0;
  for(int i=0;i<300;i++)length+=route(block+length,7,100,"192.0.2.99");
  memcpy(append_packet(length),block,length);
 }
 add_route(7,1,"192.0.2.1");done();expect("wlan0",0,"192.0.2.1");cases++;
 for(int point=1;point<=8;point++) {add_route(7,0,"192.0.2.1");done();injected=point;expect("wlan0",EIO,"");cases++;}
 add_route(7,0,"192.0.2.1");done();send_again=read_again=interrupt_wait=1;expect("wlan0",0,"192.0.2.1");cases++;
 add_route(7,0,"192.0.2.1");done();short_send=1;expect("wlan0",EIO,"");cases++;
 for(int kind=1;kind<=4;kind++){done();spoof=kind;expect("wlan0",EPROTO,"");cases++;}
 done();truncated_reply=1;expect("wlan0",EMSGSIZE,"");cases++;
 memset(append_packet(65537),0,65537);expect("wlan0",EMSGSIZE,"");cases++;
 append_packet(0);expect("wlan0",EPROTO,"");cases++;
 add_route(7,0,"192.0.2.1");add_control(NLMSG_DONE,0,NLM_F_MULTI|NLM_F_DUMP_INTR);expect("wlan0",EAGAIN,"");cases++;
 add_route(7,0,"192.0.2.1");add_control(NLMSG_ERROR,-EACCES,0);expect("wlan0",EACCES,"");cases++;
 add_control(NLMSG_ERROR,0,0);add_route(7,0,"192.0.2.1");done();expect("wlan0",0,"192.0.2.1");cases++;
 add_control(NLMSG_DONE,-ENOBUFS,NLM_F_MULTI);expect("wlan0",ENOBUFS,"");cases++;
 add_control(NLMSG_DONE,1,NLM_F_MULTI);expect("wlan0",EPROTO,"");cases++;
 add_control(NLMSG_OVERRUN,0,0);expect("wlan0",ENOBUFS,"");cases++;
 for(int malformed=0;malformed<9;malformed++) {
  add_route(7,0,"192.0.2.1");struct nlmsghdr *h=(struct nlmsghdr *)plan[0].bytes;
  struct rtattr *a=(struct rtattr *)(plan[0].bytes+sizeof(*h)+sizeof(struct rtmsg));
  switch(malformed) {
  case 0:h->nlmsg_len=15;break;case 1:h->nlmsg_len++;break;case 2:h->nlmsg_len=NLMSG_LENGTH(1);plan[0].length=h->nlmsg_len;break;
  case 3:a->rta_len=3;break;case 4:a->rta_len=500;break;case 5:a->rta_len=7;break;
  case 6:a->rta_type=RTA_PRIORITY;break;case 7:h->nlmsg_flags=0;break;case 8:h->nlmsg_type=RTM_DELLINK;break;
  }
  done();expect("wlan0",EPROTO,"");cases++;
 }
 // Wrong-sequence chatter cannot extend an absolute request deadline.
 for(int i=0;i<20;i++){add_control(NLMSG_NOOP,0,0);((struct nlmsghdr *)plan[packets-1].bytes)->nlmsg_seq=2;}
 uint64_t start=now_ns();expect("wlan0",ETIMEDOUT,"");assert(now_ns()-start<1000000000);cases++;
 add_route(7,0,"192.0.2.1");start=now_ns();expect("wlan0",ETIMEDOUT,"");assert(now_ns()-start<1000000000);cases++;
 // Closing fd 0 must not make a valid socket look like an open failure.
 int saved=dup(STDIN_FILENO);assert(saved>=0);close(STDIN_FILENO);done();expect("wlan0",0,"");assert(dup2(saved,STDIN_FILENO)==STDIN_FILENO);close(saved);cases++;
 pthread_t thread;assert(!pthread_create(&thread,NULL,cancelled_query,NULL));
 pthread_mutex_lock(&wait_lock);while(!read_waiting)pthread_cond_wait(&wait_changed,&wait_lock);pthread_mutex_unlock(&wait_lock);
 assert(!pthread_cancel(thread));void *result;assert(!pthread_join(thread,&result)&&result==PTHREAD_CANCELED);
 assert(fcntl(query_fd,F_GETFD)==-1&&errno==EBADF);clear();assert(descriptor_count()==baseline);cases++;
 // Unaligned and truncated_replyd wire vectors are also exercised on ARMv6.
 unsigned char unaligned[513];memset(bytes,0,sizeof(bytes));size=route(bytes,7,0,"192.0.2.1");memcpy(unaligned+1,bytes,size);
 struct gateway_candidate best={0};int complete=0;
 assert(!gateway_messages(unaligned+1,size,1,424242,7,&best,&complete)&&best.found);cases++;
 uint32_t random=0x12345678;
 for(int i=0;i<10000;i++) {
  for(size_t j=0;j<sizeof(bytes);j++){random=random*1664525+1013904223;bytes[j]=random>>24;}
  struct nlmsghdr h={.nlmsg_len=16+(random%497),.nlmsg_type=RTM_NEWROUTE,.nlmsg_flags=NLM_F_MULTI,.nlmsg_seq=1,.nlmsg_pid=424242};memcpy(bytes,&h,sizeof(h));
  memset(&best,0,sizeof(best));complete=0;(void)gateway_messages(bytes,h.nlmsg_len,1,424242,7,&best,&complete);
 }
 cases++;assert(descriptor_count()==baseline);printf("GATEWAY_CASES=%d\n",cases);return 0;
}
