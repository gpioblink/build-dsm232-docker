// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "command-protocol.h"
#ifndef CNC_COMMAND_SDK
#define CNC_COMMAND_SDK "/dlink/mysyscmd.sdk"
#endif
#ifndef CNC_COMMAND_READY
#define CNC_COMMAND_READY "/var/syscmd_flag"
#endif
static volatile sig_atomic_t command_shutdown;
static void command_signal(int number) { (void)number;command_shutdown=1; }
static int daemon_now(uint64_t *now)
{
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time))return -1;
	*now=(uint64_t)time.tv_sec*1000000000+time.tv_nsec;return 0;
}
static int daemon_execute(const char *command,uint64_t deadline)
{
	long limit=sysconf(_SC_OPEN_MAX);
	pid_t child,waited;
	int status,error;
	uint64_t now;
	if(limit<0)return -errno;
	if(daemon_now(&now))return -errno;
	if(now>=deadline)return -ETIMEDOUT;
	child=fork();if(child<0)return -errno;
	if(!child) {
		char *const arguments[]={"/bin/sh","-c",(char *)command,NULL};
		if(setpgid(0,0))_exit(126);
		if(close_range(3,UINT_MAX,0))for(long fd=3;fd<limit;fd++)close(fd);
		execv(arguments[0],arguments);_exit(127);
	}
	/* The unreaped leader reserves this PID while the owned process group
	 * is signalled. A successful daemonizing command may leave its service
	 * running, as with the original SDK system() contract. */
	if(setpgid(child,child)&&errno!=EACCES&&errno!=ESRCH) {error=errno;goto kill;}
	for(;;) {
		waited=waitpid(child,&status,WNOHANG);
		if(waited==child) {
			if(WIFEXITED(status))return WEXITSTATUS(status);
			if(WIFSIGNALED(status))return 256+WTERMSIG(status);
			return -EIO;
		}
		if(waited<0&&errno!=EINTR)return -errno;
		if(command_shutdown){error=ESHUTDOWN;goto kill;}
		if(daemon_now(&now)){error=errno;goto kill;}
		if(now>=deadline){error=ETIMEDOUT;goto kill;}
		/* Signals interrupt this short wait; no busy or unbounded wait. */
		(void)poll(NULL,0,10);
	}
kill:
	(void)kill(-child,SIGKILL);(void)kill(child,SIGKILL);
	while(waitpid(child,&status,0)<0&&errno==EINTR) {}
	return -error;
}
static int ready_create(struct stat *owned)
{
	char text[32],temporary[PATH_MAX];
	struct stat existing;
	int fd,size,error=0;size_t done=0;
	if(!lstat(CNC_COMMAND_READY,&existing)) {
		if(!S_ISREG(existing.st_mode)){errno=EINVAL;return -1;}
	} else if(errno!=ENOENT)return -1;
	if(snprintf(temporary,sizeof(temporary),"%s.%ld.XXXXXX",CNC_COMMAND_READY,(long)getpid())>=(int)sizeof(temporary)){errno=ENAMETOOLONG;return -1;}
	fd=mkostemp(temporary,O_CLOEXEC);
	if(fd<0)return -1;
	if(fstat(fd,owned))error=errno;
	if(!error&&fchmod(fd,0644))error=errno;
	size=snprintf(text,sizeof(text),"%ld\n",(long)getpid());
	while(!error&&done<(size_t)size) {
		ssize_t count=write(fd,text+done,(size_t)size-done);
		if(count<0&&errno==EINTR)continue;
		if(count<=0){error=count<0?errno:EIO;break;}
		done+=(size_t)count;
	}
	if(close(fd)&&!error)error=errno;
	if(!error&&rename(temporary,CNC_COMMAND_READY))error=errno;
	(void)unlink(temporary);
	if(error){errno=error;return -1;}
	return 0;
}
static void ready_remove(const struct stat *owned)
{
	struct stat current;
	if(!lstat(CNC_COMMAND_READY,&current)&&current.st_dev==owned->st_dev&&current.st_ino==owned->st_ino)
		(void)unlink(CNC_COMMAND_READY);
}
static int daemon_run(void)
{
	struct sockaddr_in local={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK),.sin_port=htons(CNC_COMMAND_PORT)};
	struct stat ready={0};
	struct sigaction action={.sa_handler=command_signal},old_term,old_int;
	int fd=-1,result=1,published=0,signals=0,error;
	fd=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);if(fd<0)goto out;
	/* Exclusive binding: an old/new daemon cannot consume the other's job. */
	if(bind(fd,(struct sockaddr *)&local,sizeof(local)))goto out;
	sigemptyset(&action.sa_mask);
	if(sigaction(SIGTERM,&action,&old_term))goto out;
	if(sigaction(SIGINT,&action,&old_int)){sigaction(SIGTERM,&old_term,NULL);goto out;}signals=1;
	if(ready_create(&ready))goto out;
	published=1;
	while(!command_shutdown) {
		unsigned char packet[CNC_COMMAND_HEADER+CNC_COMMAND_MAX],reply[CNC_COMMAND_REPLY];
		struct sockaddr_in sender={0};
		struct iovec vector={packet,sizeof(packet)};
		struct msghdr message={.msg_name=&sender,.msg_namelen=sizeof(sender),.msg_iov=&vector,.msg_iovlen=1};
		struct pollfd descriptor={fd,POLLIN,0};
		uint64_t now,deadline,id=0;
		const unsigned char *text=packet;
		size_t length;
		int ret,checked=0;
		ssize_t received;
		/* A signal may arrive after the loop condition but before poll.
		 * Bound idle waiting so that shutdown cannot lose its wakeup. */
		ret=poll(&descriptor,1,100);
		if(!ret)continue;
		if(ret<0&&errno==EINTR)continue;
		if(ret<0)goto out;
		if(!(descriptor.revents&POLLIN)){errno=EIO;goto out;}
		received=recvmsg(fd,&message,MSG_DONTWAIT|MSG_TRUNC);
		if(received<0&&(errno==EAGAIN||errno==EINTR))continue;
		if(received<0)goto out;
		if(received<=0||(size_t)received>sizeof(packet)||(message.msg_flags&MSG_TRUNC)||message.msg_namelen!=sizeof(sender)||
		   sender.sin_family!=AF_INET||sender.sin_addr.s_addr!=htonl(INADDR_LOOPBACK))continue;
		if(daemon_now(&now))goto out;
		deadline=now+(uint64_t)CNC_COMMAND_TIMEOUT*1000000;
		length=(size_t)received;
		if(length>=CNC_COMMAND_HEADER&&!memcmp(packet,cnc_command_request_magic,8)) {
			checked=1;id=cnc_command_get64(packet+8);
			uint64_t requested=cnc_command_get64(packet+16);
			if(!id)continue;
			if(requested<deadline)deadline=requested;
			text+=CNC_COMMAND_HEADER;length-=CNC_COMMAND_HEADER;
		}
		if(!length||length>CNC_COMMAND_MAX||memchr(text,0,length))continue;
		char command[CNC_COMMAND_MAX+1];memcpy(command,text,length);command[length]=0;
		/* Existing SDK clients may run long firmware/update commands.
		 * Preserve their system()/ACK contract and duration. Checked wlanmgr
		 * jobs alone opt in to status reporting and execution deadlines. */
		ret=checked?daemon_execute(command,deadline):system(command);
		if(checked) {
			memcpy(reply,cnc_command_reply_magic,8);cnc_command_put64(reply+8,id);cnc_command_put_result(reply+16,ret);
			(void)sendto(fd,reply,sizeof(reply),MSG_DONTWAIT|MSG_NOSIGNAL,(struct sockaddr *)&sender,sizeof(sender));
		} else {
			static const char ack[]="syscmd finish!!";
			(void)sendto(fd,ack,sizeof(ack)-1,MSG_DONTWAIT|MSG_NOSIGNAL,(struct sockaddr *)&sender,sizeof(sender));
		}
	}
	result=0;
out:
	error=errno;if(published)ready_remove(&ready);if(fd>=0)close(fd);
	if(signals){sigaction(SIGTERM,&old_term,NULL);sigaction(SIGINT,&old_int,NULL);}
	if(result){errno=error;perror("SDK command daemon");}
	return result;
}
int main(int argc,char **argv)
{
	int daemon=0;
	for(int i=1;i<argc;i++) {
		if(argv[i][0]!='-'||!argv[i][1])break;
		for(const char *option=argv[i]+1;*option;option++) {
			if(*option=='d')daemon=1;
			else if(*option!='v') {daemon=0;goto legacy;}
		}
	}
	if(daemon)return daemon_run();
legacy:
	execv(CNC_COMMAND_SDK,argv);perror("SDK command tool");return 1;
}
