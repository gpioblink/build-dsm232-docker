// SPDX-License-Identifier: GPL-2.0-only
/* Exact SDK monitor with explicit socket/reply/time fixtures and bounded
 * observation escapes. No raw packet is emitted by this negative control. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
static unsigned short reference_sum(const unsigned char *bytes,size_t size)
{
 unsigned int sum=0;
 while(size>1){sum+=((unsigned int)bytes[0]<<8)|bytes[1];bytes+=2;size-=2;}
 if(size)sum+=(unsigned int)bytes[0]<<8;
 while(sum>>16)sum=(sum&65535)+(sum>>16);
 return (unsigned short)~sum;
}
static void reference_checksum(unsigned char *bytes,size_t size,size_t offset)
{
 bytes[offset]=bytes[offset+1]=0;unsigned short sum=reference_sum(bytes,size);
 bytes[offset]=sum>>8;bytes[offset+1]=sum;assert(!reference_sum(bytes,size));
}
static jmp_buf escaped;
static unsigned char sent[2][64];
static int sends,waits,error_mode;
static int fixture_socket(int domain,int type,int protocol){assert(domain==AF_INET&&type==SOCK_RAW&&protocol==1);return 3;}
static int fixture_fcntl(int fd,int command,...){assert(fd==3&&(command==F_GETFL||command==F_SETFL));return 0;}
static ssize_t fixture_send(int fd,const void *bytes,size_t size,int flags,const struct sockaddr *to,socklen_t length)
{
 assert(fd==3&&size==64&&!flags&&length==sizeof(struct sockaddr_in)&&to->sa_family==AF_INET);
 if(error_mode){if(++sends==100)longjmp(escaped,1);errno=ENETUNREACH;return -1;}
 assert(sends<2);if(!sends)assert(!reference_sum(bytes,size));memcpy(sent[sends++],bytes,size);if(sends==2)longjmp(escaped,1);return size;
}
static ssize_t fixture_recv(int fd,void *bytes,size_t capacity,int flags,struct sockaddr *from,socklen_t *length)
{
 assert(fd==3&&capacity>=84&&!flags&&*length==sizeof(struct sockaddr_in));
 unsigned char packet[84]={0};packet[0]=0x45;packet[2]=0;packet[3]=84;packet[9]=1;
 packet[8]=64;assert(inet_pton(AF_INET,"192.0.2.1",packet+12)==1);
 assert(inet_pton(AF_INET,"192.0.2.10",packet+16)==1);
 memcpy(packet+20,sent[0],64);packet[20]=ICMP_ECHOREPLY;
 reference_checksum(packet+20,64,2);reference_checksum(packet,20,10);
 memcpy(bytes,packet,sizeof(packet));
 struct sockaddr_in sender={.sin_family=AF_INET};memcpy(&sender.sin_addr,packet+12,4);
 memcpy(from,&sender,sizeof(sender));*length=sizeof(sender);return sizeof(packet);
}
static unsigned int fixture_sleep(unsigned int seconds){assert(seconds==1);waits++;return 0;}
static int fixture_usleep(useconds_t usec){assert(usec==50000);waits++;return 0;}
static int fixture_close(int fd){assert(fd==3);return 0;}
#define socket fixture_socket
#define fcntl fixture_fcntl
#define sendto fixture_send
#define recvfrom fixture_recv
#define sleep fixture_sleep
#define usleep fixture_usleep
#define close fixture_close
#include "/work/runtime/vendor-sources/dlink/wlanmgr/myping.c"
#undef socket
#undef fcntl
#undef sendto
#undef recvfrom
#undef sleep
#undef usleep
#undef close
int mygateway(char *address){*address=0;return 0;}
int main(void)
{
 if(!setjmp(escaped))ping("192.0.2.1");
 assert(sends==2&&sent[0][0]==ICMP_ECHO&&sent[1][0]==0x45&&waits==30);
 printf("SDK_REUSED_RECEIVE_BUFFER first_type=%u second_type=%u\n",sent[0][0],sent[1][0]);
 sends=waits=0;error_mode=1;
 if(!setjmp(escaped))ping("192.0.2.1");
 assert(sends==100&&!waits);
 printf("SDK_UNBOUNDED_SEND_RETRY sends=%d waits=%d (fixture escape)\n",sends,waits);
 puts("SDK_VALID_REPLY_CHECKSUMS=1");
 puts("SDK_PING_NEGATIVE_CONTROLS=2");return 0;
}
