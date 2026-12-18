// SPDX-License-Identifier: GPL-2.0-only
/* Full client with real loopback UDP/threads/deadlines; replies and selected
 * resource/syscall errors are explicit fixtures, never a command daemon. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "command-protocol.h"
static int injected,calls;
static int fail(void) {if(injected&&++calls==injected){errno=EIO;return 1;}return 0;}
static void *allocation(size_t a,size_t b) {return fail()?NULL:calloc(a,b);}
static int mutex_init(pthread_mutex_t *m,const pthread_mutexattr_t *a) {return fail()?ENOMEM:pthread_mutex_init(m,a);}
static int make_pipe(int *fds,int flags) {return fail()?-1:pipe2(fds,flags);}
static int make_socket(int domain,int type,int protocol) {return fail()?-1:socket(domain,type,protocol);}
static int connect_socket(int fd,const struct sockaddr *peer,socklen_t length) {return fail()?-1:connect(fd,peer,length);}
static int wait_socket(struct pollfd *fds,nfds_t n,int timeout) {return fail()?-1:poll(fds,n,timeout);}
static ssize_t send_packet(int fd,const void *data,size_t size,int flags) {return fail()?-1:send(fd,data,size,flags);}
static ssize_t receive_packet(int fd,struct msghdr *message,int flags) {return fail()?-1:recvmsg(fd,message,flags);}
#define calloc allocation
#define pthread_mutex_init mutex_init
#define pipe2 make_pipe
#define socket make_socket
#define connect connect_socket
#define poll wait_socket
#define send send_packet
#define recvmsg receive_packet
#include "command-control.c"
#undef calloc
#undef pthread_mutex_init
#undef pipe2
#undef socket
#undef connect
#undef poll
#undef send
#undef recvmsg

enum mode { GOOD,EXIT_ERROR,SERVER_ERROR,SIGNAL_ERROR,BAD_STATUS,BAD_MAGIC,SHORT_REPLY,LONG_REPLY,LEGACY,SILENT,WRONG_THEN_GOOD,NOISE,DELAY,SPOOF };
struct peer_fixture {
	int fd,cancel[2];pthread_t thread;pthread_mutex_t lock;pthread_cond_t changed;
	enum mode mode;unsigned int requests;uint64_t last_id,previous_id;uint16_t port;
};
static struct peer_fixture peer;
static uint64_t now_ns(void) {struct timespec t;assert(!clock_gettime(CLOCK_MONOTONIC,&t));return (uint64_t)t.tv_sec*1000000000+t.tv_nsec;}
static void *server(void *unused)
{
	for(;;) {
		struct pollfd fds[]={{peer.fd,POLLIN,0},{peer.cancel[0],POLLIN,0}};
		int ret=poll(fds,2,-1);assert(ret>0);if(fds[1].revents)return NULL;
		unsigned char request[512],reply[64]={0};struct sockaddr_in sender;socklen_t length=sizeof(sender);
		ssize_t size=recvfrom(peer.fd,request,sizeof(request),0,(struct sockaddr *)&sender,&length);
		assert(size>CNC_COMMAND_HEADER&&size<=CNC_COMMAND_HEADER+CNC_COMMAND_MAX);
		assert(!memcmp(request,cnc_command_request_magic,8));
		uint64_t id=cnc_command_get64(request+8),deadline=cnc_command_get64(request+16);
		assert(id&&deadline&&length==sizeof(sender)&&sender.sin_addr.s_addr==htonl(INADDR_LOOPBACK));
		pthread_mutex_lock(&peer.lock);peer.previous_id=peer.last_id;peer.last_id=id;peer.requests++;
		enum mode mode=peer.mode;uint64_t previous=peer.previous_id;pthread_cond_broadcast(&peer.changed);pthread_mutex_unlock(&peer.lock);
		memcpy(reply,cnc_command_reply_magic,8);cnc_command_put64(reply+8,id);cnc_command_put_result(reply+16,0);
		if(mode==SILENT)continue;
		if(mode==DELAY)usleep(100000);
		if(mode==EXIT_ERROR)cnc_command_put_result(reply+16,7);
		if(mode==SERVER_ERROR)cnc_command_put_result(reply+16,-EACCES);
		if(mode==SIGNAL_ERROR)cnc_command_put_result(reply+16,256+SIGTERM);
		if(mode==BAD_STATUS)cnc_command_put_result(reply+16,-5000);
		if(mode==BAD_MAGIC)reply[2]^=1;
		size_t count=CNC_COMMAND_REPLY;
		if(mode==SHORT_REPLY)count--;
		if(mode==LONG_REPLY)count++;
		if(mode==LEGACY){memcpy(reply,"syscmd finish!!",14);count=14;}
		if(mode==SPOOF) {
			int other=socket(AF_INET,SOCK_DGRAM,0);assert(other>=0);
			unsigned char bad[20]={0};assert(sendto(other,bad,sizeof(bad),0,(struct sockaddr *)&sender,sizeof(sender))==sizeof(bad));close(other);
		}
		if(mode==WRONG_THEN_GOOD||mode==NOISE) {
			cnc_command_put64(reply+8,previous?previous:id+1);
			unsigned int times=mode==NOISE?100:1;
			for(unsigned int i=0;i<times;i++) {
				assert(sendto(peer.fd,reply,count,0,(struct sockaddr *)&sender,sizeof(sender))==(ssize_t)count);
				if(mode==NOISE)usleep(1000);
			}
			if(mode==NOISE)continue;
			cnc_command_put64(reply+8,id);
		}
		assert(sendto(peer.fd,reply,count,0,(struct sockaddr *)&sender,sizeof(sender))==(ssize_t)count);
	}
}
static void set_mode(enum mode mode)
{pthread_mutex_lock(&peer.lock);peer.mode=mode;pthread_mutex_unlock(&peer.lock);}
static void wait_request(unsigned int count)
{pthread_mutex_lock(&peer.lock);while(peer.requests<count)pthread_cond_wait(&peer.changed,&peer.lock);pthread_mutex_unlock(&peer.lock);}
static unsigned int requests(void)
{unsigned int n;pthread_mutex_lock(&peer.lock);n=peer.requests;pthread_mutex_unlock(&peer.lock);return n;}
static uint64_t last_id(void)
{uint64_t id;pthread_mutex_lock(&peer.lock);id=peer.last_id;pthread_mutex_unlock(&peer.lock);return id;}
static int descriptor_count(void)
{DIR *d=opendir("/proc/self/fd");assert(d);int n=0;while(readdir(d))n++;closedir(d);return n;}
struct call {struct cnc_command_control *control;unsigned int timeout;int ret,error;};
static void *request_thread(void *argument)
{struct call *call=argument;call->ret=cnc_command_request(call->control,"true",call->timeout,NULL);call->error=errno;return NULL;}
int main(void)
{
	peer.fd=socket(AF_INET,SOCK_DGRAM,0);assert(peer.fd>=0&&!pipe(peer.cancel));
	struct sockaddr_in address={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};socklen_t length=sizeof(address);
	assert(!bind(peer.fd,(struct sockaddr *)&address,sizeof(address))&&!getsockname(peer.fd,(struct sockaddr *)&address,&length));peer.port=ntohs(address.sin_port);
	assert(!pthread_mutex_init(&peer.lock,NULL)&&!pthread_cond_init(&peer.changed,NULL)&&!pthread_create(&peer.thread,NULL,server,NULL));
	int baseline=descriptor_count(),cases=0,status;struct cnc_command_control *control=NULL;
	assert(cnc_command_open(NULL,peer.port)==-1&&errno==EINVAL);cases++;
	assert(cnc_command_open(&control,0)==-1&&errno==EINVAL&&!control);cases++;
	for(int point=1;point<=4;point++) {
		injected=point;calls=0;assert(cnc_command_open(&control,peer.port)==-1&&!control);injected=0;
		assert(descriptor_count()==baseline);cases++;
	}
	assert(!cnc_command_open(&control,peer.port));assert(descriptor_count()==baseline+2);cases++;
	assert(!cnc_command_request(control,"true",500,&status)&&!status);cases++;
	assert(cnc_command_request(NULL,"true",100,NULL)==-1&&errno==EINVAL);cases++;
	assert(cnc_command_request(control,NULL,100,NULL)==-1&&errno==EINVAL);cases++;
	assert(cnc_command_request(control,"",100,NULL)==-1&&errno==EMSGSIZE);cases++;
	assert(cnc_command_request(control,"true",0,NULL)==-1&&errno==EINVAL);cases++;
	assert(cnc_command_request(control,"true",CNC_COMMAND_TIMEOUT+1,NULL)==-1&&errno==EINVAL);cases++;
	char command[257];memset(command,'x',255);command[255]=0;
	assert(!cnc_command_request(control,command,500,NULL));cases++;
	command[255]='x';command[256]=0;assert(cnc_command_request(control,command,100,NULL)==-1&&errno==EMSGSIZE);cases++;
	static const struct {enum mode mode;int error,result;} replies[]={
		{EXIT_ERROR,EREMOTEIO,7},{SERVER_ERROR,EACCES,-EACCES},{SIGNAL_ERROR,EREMOTEIO,256+SIGTERM},
		{BAD_STATUS,EPROTO,CNC_COMMAND_UNKNOWN},{BAD_MAGIC,EPROTO,CNC_COMMAND_UNKNOWN},
		{SHORT_REPLY,EPROTO,CNC_COMMAND_UNKNOWN},{LONG_REPLY,EPROTO,CNC_COMMAND_UNKNOWN},{LEGACY,EPROTO,CNC_COMMAND_UNKNOWN},
	};
	for(unsigned int i=0;i<sizeof(replies)/sizeof(*replies);i++) {
		set_mode(replies[i].mode);assert(cnc_command_request(control,"true",500,&status)==-1&&errno==replies[i].error&&status==replies[i].result);cases++;
	}
	set_mode(WRONG_THEN_GOOD);assert(!cnc_command_request(control,"true",500,NULL));cases++;
	set_mode(SPOOF);assert(!cnc_command_request(control,"true",500,NULL));cases++;
	set_mode(NOISE);uint64_t start=now_ns();assert(cnc_command_request(control,"true",30,NULL)==-1&&errno==ETIMEDOUT);
	assert(now_ns()-start<300000000ULL);usleep(150000);cases++;
	set_mode(SILENT);assert(cnc_command_request(control,"true",20,NULL)==-1&&errno==ETIMEDOUT);cases++;
	set_mode(WRONG_THEN_GOOD);assert(!cnc_command_request(control,"true",500,NULL));cases++;
	set_mode(GOOD);
	for(int point=1;point<=5;point++) {
		injected=point;calls=0;assert(cnc_command_request(control,"true",500,NULL)==-1);injected=0;
		assert(descriptor_count()==baseline+2);cases++;
	}
	assert(!cnc_command_request(control,"true",500,NULL));cases++;
	uint32_t prior=command_sequence;command_sequence=UINT32_MAX;
	assert(cnc_command_request(control,"true",500,NULL)==-1&&errno==EOVERFLOW);command_sequence=prior;cases++;
	set_mode(DELAY);unsigned int before=requests();struct call first={control,500,0,0};pthread_t a;
	assert(!pthread_create(&a,NULL,request_thread,&first));wait_request(before+1);
	assert(cnc_command_request(control,"true",20,NULL)==-1&&errno==ETIMEDOUT);
	assert(!pthread_join(a,NULL)&&!first.ret&&requests()==before+1);cases++;
	set_mode(SILENT);before=requests();struct call pending={control,500,0,0},queued={control,500,0,0};pthread_t b;
	assert(!pthread_create(&a,NULL,request_thread,&pending));wait_request(before+1);
	assert(!pthread_create(&b,NULL,request_thread,&queued));cnc_command_stop(control);
	assert(!pthread_join(a,NULL)&&!pthread_join(b,NULL));
	assert(pending.ret==-1&&pending.error==ESHUTDOWN&&queued.ret==-1&&queued.error==ESHUTDOWN);cases++;
	assert(cnc_command_request(control,"true",500,NULL)==-1&&errno==ESHUTDOWN);cases++;
	cnc_command_destroy(control);assert(descriptor_count()==baseline);cases++;
	set_mode(GOOD);assert(!cnc_command_open(&control,peer.port));
	uint64_t old=last_id();assert(!cnc_command_request(control,"true",500,NULL)&&last_id()!=old);cnc_command_destroy(control);cases++;
	int saved_stdin=dup(0);assert(saved_stdin>=0&&!close(0));assert(!cnc_command_open(&control,peer.port));
	assert(control->cancel[0]==0&&!cnc_command_request(control,"true",500,NULL));cnc_command_destroy(control);
	assert(dup2(saved_stdin,0)==0&&!close(saved_stdin));cases++;
	assert(descriptor_count()==baseline);assert(write(peer.cancel[1],"x",1)==1&&!pthread_join(peer.thread,NULL));
	close(peer.fd);close(peer.cancel[0]);close(peer.cancel[1]);pthread_cond_destroy(&peer.changed);pthread_mutex_destroy(&peer.lock);
	printf("COMMAND_CLIENT_CASES=%d\n",cases);return 0;
}
