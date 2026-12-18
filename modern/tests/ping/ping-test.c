// SPDX-License-Identifier: GPL-2.0-only
/* Complete echo/worker implementation. Network packet/source/route and syscall
 * faults are explicit fixtures; datagram sockets, poll, pipes, threads and
 * monotonic waits are real. No Internet or physical radio traffic is sent. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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
#include "wifi-gateway.h"
enum packet_mode {GOOD,OPTIONS,SILENT,REQUEST,CODE,IDENTIFIER,SEQUENCE,PAYLOAD,ICMP_SUM,VERSION,SMALL_HEADER,LARGE_HEADER,
 SHORT_TOTAL,LONG_TOTAL,PROTOCOL,MORE_FRAGMENTS,FRAGMENT_OFFSET,RESERVED_FLAG,IP_SUM,IP_SOURCE,SENDER_SOURCE,SENDER_FAMILY,SENDER_LENGTH,
 TRUNCATED,EMPTY,OLD_THEN_GOOD,NOISE};
static enum packet_mode mode;
static int raw_fd=-1,peer_fd=-1,setup_fault,setup_calls;
static _Atomic int socket_fail,bind_fail,send_fail,short_send,poll_fail,recv_fail,recv_again,poll_interrupt,recv_delay,wake_fail,join_fail;
static _Atomic int sends,bindings,route_calls,route_fail;
static int clock_fail,clock_calls;
static char route_address[16]="192.0.2.1",last_target[16];
static unsigned char last_request[64],previous_request[64];
static int setup_failure(void){if(setup_fault&&++setup_calls==setup_fault){errno=ENOMEM;return 1;}return 0;}
static void *test_calloc(size_t a,size_t b){return setup_failure()?NULL:calloc(a,b);}
static int test_mutex(pthread_mutex_t *lock,const pthread_mutexattr_t *attributes){return setup_failure()?ENOMEM:pthread_mutex_init(lock,attributes);}
static int test_pipe(int *fds,int flags){return setup_failure()?-1:pipe2(fds,flags);}
static int test_thread(pthread_t *id,const pthread_attr_t *attr,void *(*worker)(void *),void *data){return setup_failure()?EAGAIN:pthread_create(id,attr,worker,data);}
static int test_join(pthread_t id,void **result){if(atomic_exchange(&join_fail,0))return EBUSY;return pthread_join(id,result);}
static int test_clock(clockid_t id,struct timespec *time){if(clock_fail&&++clock_calls==clock_fail){errno=EIO;return -1;}return clock_gettime(id,time);}
static uint16_t checksum(const unsigned char *bytes,size_t size)
{unsigned long sum=0;for(size_t i=0;i<size;i++)sum+=(unsigned long)bytes[i]<<(i%2?0:8);while(sum>65535)sum=(sum&65535)+(sum>>16);return (uint16_t)(65535-sum);}
static void fix_ip(unsigned char *bytes,size_t header)
{bytes[10]=bytes[11]=0;uint16_t sum=checksum(bytes,header);bytes[10]=sum>>8;bytes[11]=sum;}
static void fix_icmp(unsigned char *bytes,size_t header)
{bytes[header+2]=bytes[header+3]=0;uint16_t sum=checksum(bytes+header,64);bytes[header+2]=sum>>8;bytes[header+3]=sum;}
static int test_socket(int domain,int type,int protocol)
{
 assert(domain==AF_INET&&type==(SOCK_RAW|SOCK_NONBLOCK|SOCK_CLOEXEC)&&protocol==IPPROTO_ICMP);
 if(atomic_exchange(&socket_fail,0)){errno=EPERM;return -1;}
 int pair[2];assert(raw_fd<0&&!socketpair(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0,pair));raw_fd=pair[0];peer_fd=pair[1];return raw_fd;
}
static int test_bind(int fd,int level,int option,const void *value,socklen_t length)
{
 assert(fd==raw_fd&&level==SOL_SOCKET&&option==SO_BINDTODEVICE&&length==6&&!memcmp(value,"wlan0",6));atomic_fetch_add(&bindings,1);
 if(atomic_exchange(&bind_fail,0)){errno=ENODEV;return -1;}return 0;
}
static int test_close(int fd)
{if(fd==raw_fd){close(peer_fd);raw_fd=peer_fd=-1;}return close(fd);}
static int test_poll(struct pollfd *fds,nfds_t n,int timeout)
{
 if(atomic_exchange(&poll_fail,0)){errno=EIO;return -1;}
 if(atomic_exchange(&poll_interrupt,0)){errno=EINTR;return -1;}
 return poll(fds,n,timeout);
}
static ssize_t test_write(int fd,const void *bytes,size_t size)
{if(atomic_exchange(&wake_fail,0)){errno=EIO;return -1;}return write(fd,bytes,size);}
static ssize_t test_send(int fd,const void *bytes,size_t size,int flags,const struct sockaddr *address,socklen_t length)
{
 const struct sockaddr_in *target=(const struct sockaddr_in *)address;
 assert(fd==raw_fd&&size==64&&flags==(MSG_DONTWAIT|MSG_NOSIGNAL)&&length==sizeof(*target)&&target->sin_family==AF_INET);
 assert(!checksum(bytes,size));assert(((const unsigned char *)bytes)[0]==ICMP_ECHO);
 memcpy(previous_request,last_request,64);memcpy(last_request,bytes,64);assert(inet_ntop(AF_INET,&target->sin_addr,last_target,sizeof(last_target)));
 atomic_fetch_add(&sends,1);
 if(atomic_load(&send_fail)){errno=ENETUNREACH;return -1;}
 if(atomic_exchange(&short_send,0))return size-1;
 if(mode==SILENT)return size;
 unsigned char packet[300]={0};size_t header=mode==OPTIONS?60:20,total=header+64;
 packet[0]=0x40|(header/4);packet[2]=total>>8;packet[3]=total;packet[9]=IPPROTO_ICMP;packet[8]=64;
 memcpy(packet+12,&target->sin_addr,4);assert(inet_pton(AF_INET,"192.0.2.10",packet+16)==1);
 memcpy(packet+header,bytes,64);packet[header]=ICMP_ECHOREPLY;
 switch(mode) {
 case REQUEST:case NOISE:packet[header]=ICMP_ECHO;break;case CODE:packet[header+1]=1;break;
 case IDENTIFIER:packet[header+4]^=1;break;case SEQUENCE:packet[header+7]^=1;break;case PAYLOAD:packet[header+40]^=1;break;
 case VERSION:packet[0]=0x65;break;case SMALL_HEADER:packet[0]=0x44;break;case LARGE_HEADER:packet[0]=0x4f;break;
 case SHORT_TOTAL:packet[3]--;break;case LONG_TOTAL:packet[3]++;break;case PROTOCOL:packet[9]=17;break;
 case MORE_FRAGMENTS:packet[6]=0x20;break;case FRAGMENT_OFFSET:packet[7]=1;break;case RESERVED_FLAG:packet[6]=0x80;break;
 case IP_SOURCE:assert(inet_pton(AF_INET,"192.0.2.99",packet+12)==1);break;default:break;
 }
 fix_icmp(packet,header);fix_ip(packet,header);
 if(mode==IP_SUM)packet[10]^=1;
 if(mode==ICMP_SUM)packet[header+2]^=1;
 if(mode==OLD_THEN_GOOD) {
  unsigned char old[84];memcpy(old,packet,84);memcpy(old+20,previous_request,64);old[20]=ICMP_ECHOREPLY;fix_icmp(old,20);
  assert(send(peer_fd,old,sizeof(old),MSG_NOSIGNAL)==sizeof(old));
 }
 int count=mode==NOISE?100:1;
 size_t send_size=mode==TRUNCATED?sizeof(packet):mode==EMPTY?0:total;
 for(int i=0;i<count;i++)assert(send(peer_fd,packet,send_size,MSG_NOSIGNAL)==(ssize_t)send_size);
 return size;
}
static ssize_t test_recv(int fd,struct msghdr *message,int flags)
{
 assert(fd==raw_fd&&flags==(MSG_DONTWAIT|MSG_TRUNC));
 if(atomic_exchange(&recv_fail,0)){errno=EIO;return -1;}
 if(atomic_exchange(&recv_again,0)){errno=EAGAIN;return -1;}
 if(atomic_exchange(&recv_delay,0))usleep(60000);
 struct msghdr plain=*message;plain.msg_name=NULL;plain.msg_namelen=0;
 ssize_t count=recvmsg(fd,&plain,flags);if(count<0)return count;
 struct sockaddr_in sender={.sin_family=AF_INET};assert(inet_pton(AF_INET,last_target,&sender.sin_addr)==1);
 if(mode==SENDER_SOURCE)assert(inet_pton(AF_INET,"192.0.2.99",&sender.sin_addr)==1);
 if(mode==SENDER_FAMILY)sender.sin_family=AF_UNIX;
 memcpy(message->msg_name,&sender,sizeof(sender));message->msg_namelen=mode==SENDER_LENGTH?sizeof(sender)-1:sizeof(sender);message->msg_flags=plain.msg_flags;return count;
}
static int test_gateway(const char *interface,char *output,size_t capacity)
{
 assert(!strcmp(interface,"wlan0")&&capacity>=16);atomic_fetch_add(&route_calls,1);*output=0;
 if(atomic_load(&route_fail)){errno=ENODEV;return -1;}strcpy(output,route_address);return 0;
}
#define calloc test_calloc
#define pthread_mutex_init test_mutex
#define pipe2 test_pipe
#define pthread_create test_thread
#define pthread_join test_join
#define clock_gettime test_clock
#define socket test_socket
#define setsockopt test_bind
#define close test_close
#define poll test_poll
#define write test_write
#define sendto test_send
#define recvmsg test_recv
#define cnc_wifi_gateway test_gateway
#include "wifi-ping.c"
#undef calloc
#undef pthread_mutex_init
#undef pipe2
#undef pthread_create
#undef pthread_join
#undef clock_gettime
#undef socket
#undef setsockopt
#undef close
#undef poll
#undef write
#undef sendto
#undef recvmsg
#undef cnc_wifi_gateway
static int descriptors(void)
{DIR *d=opendir("/proc/self/fd");assert(d);int n=0;while(readdir(d))n++;closedir(d);return n;}
static uint64_t now_ns(void)
{struct timespec time;assert(!clock_gettime(CLOCK_MONOTONIC,&time));return (uint64_t)time.tv_sec*1000000000+time.tv_nsec;}
static void defaults(void)
{
 assert(raw_fd==-1);mode=GOOD;setup_fault=setup_calls=clock_fail=clock_calls=0;
 socket_fail=bind_fail=send_fail=short_send=poll_fail=recv_fail=recv_again=poll_interrupt=recv_delay=wake_fail=join_fail=0;
 sends=bindings=route_calls=route_fail=0;strcpy(route_address,"192.0.2.1");
}
static void probe(int error,unsigned int ignored)
{
 struct cnc_wifi_ping_result result;int before=descriptors();errno=0;
 int ret=cnc_wifi_ping_probe("wlan0","192.0.2.1",20,&result);
 if(error)assert(ret==-1&&errno==error);else assert(!ret);
 assert(result.ignored==ignored&&raw_fd==-1&&descriptors()==before);
}
static void wait_probes(struct cnc_wifi_ping *control,uint64_t count)
{
 uint64_t deadline=now_ns()+2000000000;struct cnc_wifi_ping_stats stats;
 do {assert(!cnc_wifi_ping_stats(control,&stats));if(stats.probes>=count)return;usleep(1000);}while(now_ns()<deadline);
 assert(!"monitor progress timeout");
}
static void wait_send(int count)
{uint64_t deadline=now_ns()+1000000000;while(atomic_load(&sends)<count&&now_ns()<deadline)usleep(1000);assert(atomic_load(&sends)>=count);}
static void *stop_thread(void *argument)
{assert(!cnc_wifi_ping_stop(argument));return NULL;}
int main(void)
{
 int base=descriptors(),cases=0;struct cnc_wifi_ping_result result;struct cnc_wifi_ping *control=NULL;struct cnc_wifi_ping_stats stats;
 assert(cnc_wifi_ping_probe("wlan0","192.0.2.1",20,NULL)==-1&&errno==EINVAL);cases++;
 const char *addresses[]={NULL,"","invalid","0.0.0.0","224.0.0.1","255.255.255.255","::1"};
 for(unsigned int i=0;i<sizeof(addresses)/sizeof(*addresses);i++){assert(cnc_wifi_ping_probe("wlan0",addresses[i],20,&result)==-1&&errno==EINVAL&&!result.sent);cases++;}
 assert(cnc_wifi_ping_probe("","192.0.2.1",20,&result)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_ping_probe("0123456789012345","192.0.2.1",20,&result)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_ping_probe("wlan0","192.0.2.1",0,&result)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_ping_probe("wlan0","192.0.2.1",30001,&result)==-1&&errno==EINVAL);cases++;
 defaults();probe(0,0);cases++;unsigned char previous[64];memcpy(previous,last_request,64);probe(0,0);assert(memcmp(previous,last_request,64)&&last_request[0]==ICMP_ECHO);cases++;
 defaults();mode=OPTIONS;probe(0,0);cases++;
 defaults();mode=OLD_THEN_GOOD;probe(0,1);cases++;
 for(int malformed=REQUEST;malformed<=EMPTY;malformed++) {
  defaults();mode=malformed;probe(ETIMEDOUT,1);cases++;
 }
 defaults();mode=NOISE;uint64_t start=now_ns();probe(ETIMEDOUT,100);assert(now_ns()-start<1000000000);cases++;
 defaults();mode=SILENT;probe(ETIMEDOUT,0);cases++;
 defaults();socket_fail=1;probe(EPERM,0);assert(!sends);cases++;
 defaults();bind_fail=1;probe(ENODEV,0);assert(!sends);cases++;
 defaults();send_fail=1;probe(ENETUNREACH,0);assert(sends==1);cases++;
 defaults();short_send=1;probe(EIO,0);assert(sends==1);cases++;
 defaults();poll_fail=1;probe(EIO,0);cases++;
 defaults();recv_fail=1;probe(EIO,0);cases++;
 defaults();recv_again=poll_interrupt=1;probe(0,0);cases++;
 defaults();recv_delay=1;probe(ETIMEDOUT,0);cases++;
 for(int point=1;point<=3;point++){defaults();clock_fail=point;probe(EIO,0);clock_fail=0;cases++;}
 defaults();assert(!cnc_wifi_ping_probe(NULL,"192.0.2.1",20,&result)&&!bindings);cases++;
 defaults();int saved=dup(0);assert(saved>=0&&!close(0));probe(0,0);assert(dup2(saved,0)==0&&!close(saved));cases++;
 // Unaligned IPv4/options header and complete request-payload matching.
 unsigned char wire[125]={0};wire[1]=0x4f;wire[3]=0;wire[4]=124;wire[10]=1;assert(inet_pton(AF_INET,"192.0.2.1",wire+13)==1);
 memcpy(wire+61,last_request,64);wire[61]=ICMP_ECHOREPLY;fix_icmp(wire+1,60);fix_ip(wire+1,60);
 struct sockaddr_in sender={.sin_family=AF_INET};assert(inet_pton(AF_INET,"192.0.2.1",&sender.sin_addr)==1);
 assert(ping_reply(wire+1,124,&sender,&sender.sin_addr,last_request));cases++;
 assert(cnc_wifi_ping_open(NULL,"wlan0",NULL,30,20)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_ping_open(&control,NULL,NULL,30,20)==-1&&errno==EINVAL&&!control);cases++;
 assert(cnc_wifi_ping_open(&control,"wlan0",NULL,0,20)==-1&&errno==EINVAL&&!control);cases++;
 assert(cnc_wifi_ping_open(&control,"wlan0",NULL,600001,20)==-1&&errno==EINVAL&&!control);cases++;
 assert(cnc_wifi_ping_open(&control,"wlan0","invalid",30,20)==-1&&errno==EINVAL&&!control);cases++;
 assert(cnc_wifi_ping_stats(NULL,&stats)==-1&&errno==EINVAL);cases++;
 assert(!cnc_wifi_ping_stop(NULL)&&!cnc_wifi_ping_destroy(NULL));cases++;
 for(int point=1;point<=5;point++){defaults();setup_fault=point;assert(cnc_wifi_ping_open(&control,"wlan0",NULL,30,20)==-1&&!control);setup_fault=0;assert(descriptors()==base);cases++;}
 defaults();assert(!cnc_wifi_ping_open(&control,"wlan0",NULL,30,20));wait_probes(control,2);assert(!cnc_wifi_ping_stop(control)&&!cnc_wifi_ping_stop(control));
 assert(!cnc_wifi_ping_stats(control,&stats)&&stats.replies>=2&&!stats.failures&&route_calls>=2&&!strcmp(last_target,"192.0.2.1"));assert(!cnc_wifi_ping_destroy(control));assert(descriptors()==base);cases++;
 defaults();strcpy(route_address,"");assert(!cnc_wifi_ping_open(&control,"wlan0",NULL,30,20));wait_probes(control,1);assert(!cnc_wifi_ping_stop(control));assert(!strcmp(last_target,"205.171.76.135"));assert(!cnc_wifi_ping_destroy(control));cases++;
 defaults();route_fail=1;assert(!cnc_wifi_ping_open(&control,"wlan0",NULL,30,20));wait_probes(control,1);assert(!cnc_wifi_ping_stop(control)&&!cnc_wifi_ping_stats(control,&stats));assert(stats.failures&&!sends);assert(!cnc_wifi_ping_destroy(control));cases++;
 defaults();send_fail=1;assert(!cnc_wifi_ping_open(&control,"wlan0","192.0.2.1",30,20));wait_probes(control,3);assert(!cnc_wifi_ping_stop(control));assert(sends<=4&&sends>=3);assert(!cnc_wifi_ping_destroy(control));cases++;
 defaults();mode=SILENT;assert(!cnc_wifi_ping_open(&control,"wlan0","192.0.2.1",30000,30000));wait_send(1);start=now_ns();assert(!cnc_wifi_ping_stop(control));assert(now_ns()-start<1000000000);assert(!cnc_wifi_ping_stats(control,&stats)&&stats.cancelled==1);assert(!cnc_wifi_ping_destroy(control));cases++;
 defaults();assert(!cnc_wifi_ping_open(&control,"wlan0","192.0.2.1",30000,20));wait_probes(control,1);start=now_ns();assert(!cnc_wifi_ping_stop(control));assert(now_ns()-start<1000000000);assert(!cnc_wifi_ping_destroy(control));cases++;
 defaults();assert(!cnc_wifi_ping_open(&control,"wlan0","192.0.2.1",30000,20));wait_probes(control,1);wake_fail=1;assert(cnc_wifi_ping_destroy(control)==-1&&errno==EIO);assert(!cnc_wifi_ping_destroy(control));assert(descriptors()==base);cases++;
 defaults();assert(!cnc_wifi_ping_open(&control,"wlan0","192.0.2.1",30000,20));wait_probes(control,1);join_fail=1;assert(cnc_wifi_ping_destroy(control)==-1&&errno==EBUSY);assert(!cnc_wifi_ping_destroy(control));assert(descriptors()==base);cases++;
 defaults();mode=SILENT;assert(!cnc_wifi_ping_open(&control,"wlan0","192.0.2.1",30000,30000));wait_send(1);pthread_t a,b;
 assert(!pthread_create(&a,NULL,stop_thread,control)&&!pthread_create(&b,NULL,stop_thread,control));assert(!pthread_join(a,NULL)&&!pthread_join(b,NULL));assert(!cnc_wifi_ping_destroy(control));cases++;
 defaults();saved=dup(0);assert(saved>=0&&!close(0));assert(!cnc_wifi_ping_open(&control,"wlan0","192.0.2.1",30,20));wait_probes(control,1);assert(!cnc_wifi_ping_destroy(control));assert(dup2(saved,0)==0&&!close(saved));cases++;
 assert(descriptors()==base);printf("PING_CASES=%d\n",cases);return 0;
}
