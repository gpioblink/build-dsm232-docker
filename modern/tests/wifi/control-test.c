// SPDX-License-Identifier: GPL-2.0-only
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
static int fail_step, calls;
static int fail(void) { if (fail_step && ++calls == fail_step) { errno = ENOMEM; return 1; } return 0; }
static void *allocation(size_t n, size_t s) { return fail() ? NULL : calloc(n, s); }
static int mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a) { return fail() ? ENOMEM : pthread_mutex_init(m, a); }
static char *directory(char *s) { return fail() ? NULL : mkdtemp(s); }
static int make_pipe(int fds[2], int flags) { return fail() ? -1 : pipe2(fds, flags); }
static int make_socket(int a, int b, int c) { return fail() ? -1 : socket(a,b,c); }
static int bind_socket(int fd, const struct sockaddr *a, socklen_t n) { return fail() ? -1 : bind(fd,a,n); }
static int connect_socket(int fd, const struct sockaddr *a, socklen_t n) { return fail() ? -1 : connect(fd,a,n); }
static int make_thread(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *p) { return fail() ? ENOMEM : pthread_create(t,a,f,p); }
#define calloc allocation
#define pthread_mutex_init mutex_init
#define mkdtemp directory
#define pipe2 make_pipe
#define socket make_socket
#define bind bind_socket
#define connect connect_socket
#define pthread_create make_thread
#include "wifi-control.c"
#undef calloc
#undef pthread_mutex_init
#undef mkdtemp
#undef pipe2
#undef socket
#undef bind
#undef connect
#undef pthread_create

enum mode { NORMAL, REJECT_ATTACH, SILENT_ATTACH, EARLY_EVENT, TOO_MANY_EVENTS, SILENT_PING, BAD_PING };
struct server {
	int fd, cancel[2], slow_seen, events, hold_event, callback_entered, stop_done;
	int status_requests, reconfigures, hold_status, reject_reconfigure, malformed_reconfigure;
	char status[4096];
	enum mode mode;
	struct sockaddr_un monitor, last;
	char directory[64], path[90];
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t changed;
};
static struct server server;
static int count_fds(void)
{
	DIR *d=opendir("/proc/self/fd"); assert(d); struct dirent *e; int n=0;
	while ((e=readdir(d))) if (*e->d_name!='.') n++;
	closedir(d); return n;
}
static int count_directories(void)
{
	DIR *d=opendir("/tmp"); assert(d); struct dirent *e; int n=0;
	while ((e=readdir(d))) if (!strncmp(e->d_name,"cnc-wpa-",8)) n++;
	closedir(d); return n;
}
static void send_reply(const struct sockaddr_un *to, const void *data, size_t length)
{ (void)sendto(server.fd,data,length,MSG_DONTWAIT,(const struct sockaddr *)to,sizeof(*to)); }
#ifndef CONTROL_SERVER_HOOK
#define CONTROL_SERVER_HOOK(command, from) 0
#endif
static void *serve(void *unused)
{
	(void)unused;
	for (;;) {
		struct pollfd pollers[2]={{server.fd,POLLIN,0},{server.cancel[0],POLLIN,0}};
		assert(poll(pollers,2,-1)>0); if(pollers[1].revents) return NULL;
		char command[8192]; struct sockaddr_un from; socklen_t size=sizeof(from);
		ssize_t n=recvfrom(server.fd,command,sizeof(command)-1,0,(struct sockaddr *)&from,&size); assert(n>0); command[n]=0;
		pthread_mutex_lock(&server.lock); enum mode mode=server.mode;
		if (CONTROL_SERVER_HOOK(command, &from)) { pthread_mutex_unlock(&server.lock); continue; }
		if(!strcmp(command,"ATTACH")) {
			server.monitor=from; pthread_mutex_unlock(&server.lock);
			if(mode==SILENT_ATTACH) continue;
			if(mode==EARLY_EVENT) send_reply(&from,"<3>PREATTACH\n",13);
			if(mode==TOO_MANY_EVENTS) for(int i=0;i<33;i++) { send_reply(&from,"<3>BURST\n",9); usleep(2000); }
			send_reply(&from,mode==REJECT_ATTACH?"FAIL\n":"OK\n",mode==REJECT_ATTACH?5:3); continue;
		}
		if(!strcmp(command,"SLOW")) { server.last=from; server.slow_seen=1; pthread_cond_broadcast(&server.changed); pthread_mutex_unlock(&server.lock); continue; }
		if(!strcmp(command,"STATUS")) {
			server.status_requests++;
			if(server.hold_status) { server.slow_seen=1; pthread_cond_broadcast(&server.changed); pthread_mutex_unlock(&server.lock); continue; }
			send_reply(&from,server.status,strlen(server.status)); pthread_mutex_unlock(&server.lock); continue;
		}
		if(!strcmp(command,"RECONFIGURE")) {
			server.reconfigures++; if (server.malformed_reconfigure) send_reply(&from,"garbage\n",8); else send_reply(&from,server.reject_reconfigure?"FAIL\n":"OK\n",server.reject_reconfigure?5:3);
			pthread_cond_broadcast(&server.changed); pthread_mutex_unlock(&server.lock); continue;
		}
		struct sockaddr_un monitor=server.monitor; pthread_mutex_unlock(&server.lock);
		if(!strcmp(command,"DETACH")) { send_reply(&from,"OK\n",3); continue; }
		if(!strcmp(command,"PING")) { if(mode!=SILENT_PING) send_reply(&from,mode==BAD_PING?"WRONG":"PONG\n",5); continue; }
		if(!strcmp(command,"BIG")) { char bytes[4097]; memset(bytes,'x',sizeof(bytes)); send_reply(&from,bytes,sizeof(bytes)); continue; }
		if(!strcmp(command,"NUL")) { send_reply(&from,"x\0y",3); continue; }
		if(!strcmp(command,"EMPTY")) { send_reply(&from,"",0); continue; }
		if(!strcmp(command,"FAIL")) { send_reply(&from,"FAIL\n",5); continue; }
		if(!strcmp(command,"STORM")) { for(int i=0;i<100;i++) { send_reply(&from,"<3>NOISE\n",9); usleep(1000); } continue; }
		if(!strcmp(command,"EVENT")) { send_reply(&monitor,"<3>NOTICE\n",10); send_reply(&from,"<3>IGNORE\n",10); send_reply(&from,"actual reply\n",13); continue; }
		send_reply(&from,command,n);
	}
}
#ifndef SERVER_NAME
#define SERVER_NAME "server"
#endif
static void start_server(void)
{
	memset(&server,0,sizeof(server)); server.fd=-1;
	assert(!pthread_mutex_init(&server.lock,NULL) && !pthread_cond_init(&server.changed,NULL));
	strcpy(server.directory,"/tmp/cnc-control-server-XXXXXX"); assert(mkdtemp(server.directory));
	strcpy(server.status,"wpa_state=DISCONNECTED\n");
	snprintf(server.path,sizeof(server.path),"%s/%s",server.directory,SERVER_NAME);
	server.fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0); assert(server.fd>=0);
	struct sockaddr_un address={.sun_family=AF_UNIX}; strcpy(address.sun_path,server.path);
	assert(!bind(server.fd,(struct sockaddr *)&address,sizeof(address)) && !pipe2(server.cancel,O_CLOEXEC));
	assert(!pthread_create(&server.thread,NULL,serve,NULL));
}
static void stop_server(void)
{
	assert(write(server.cancel[1],"x",1)==1 && !pthread_join(server.thread,NULL));
	close(server.fd); close(server.cancel[0]); close(server.cancel[1]); unlink(server.path); rmdir(server.directory);
	pthread_mutex_destroy(&server.lock); pthread_cond_destroy(&server.changed);
}
static void set_mode(enum mode mode)
{ pthread_mutex_lock(&server.lock); server.mode=mode; pthread_mutex_unlock(&server.lock); }
static void event(unsigned char *bytes, size_t size, void *unused)
{
	(void)unused; assert(size && (bytes[0]=='<' || !strncmp((char *)bytes,"IFNAME=",7))); pthread_mutex_lock(&server.lock);
	server.events++; server.callback_entered=1; pthread_cond_broadcast(&server.changed);
	while(server.hold_event) pthread_cond_wait(&server.changed,&server.lock);
	pthread_mutex_unlock(&server.lock);
}
static void await(int *value)
{
	struct timespec until; assert(!clock_gettime(CLOCK_REALTIME,&until)); until.tv_sec+=3;
	pthread_mutex_lock(&server.lock); while(!*value) assert(!pthread_cond_timedwait(&server.changed,&server.lock,&until)); pthread_mutex_unlock(&server.lock);
}
static struct cnc_wifi_control *open_control(unsigned int timeout)
{
	struct cnc_wifi_control *control=NULL; assert(!cnc_wifi_control_open(&control,server.path,timeout,event,NULL)); assert(control); return control;
}
static void ping_control(struct cnc_wifi_control *control)
{
	char reply[4097]; size_t size=sizeof(reply); assert(!cnc_wifi_control_request(control,"PING",reply,&size)); assert(size==5&&!memcmp(reply,"PONG\n",5));
}
struct request_job { struct cnc_wifi_control *control; int result,error,index; pthread_t thread; };
static void *slow_request(void *arg)
{
	struct request_job *job=arg; char reply[128]; size_t size=sizeof(reply);
	job->result=cnc_wifi_control_request(job->control,"SLOW",reply,&size); job->error=errno; return NULL;
}
static void *echo_requests(void *arg)
{
	struct request_job *job=arg;
	for(int i=0;i<20;i++) { char text[64],reply[64]; size_t size=sizeof(reply);
		snprintf(text,sizeof(text),"client-%d-%d",job->index,i);
		assert(!cnc_wifi_control_request(job->control,text,reply,&size) && !strcmp(text,reply));
	}
	return NULL;
}
static void *stop_control(void *arg)
{
	assert(!cnc_wifi_control_stop(arg)); pthread_mutex_lock(&server.lock); server.stop_done=1; pthread_cond_broadcast(&server.changed); pthread_mutex_unlock(&server.lock); return NULL;
}
int main(int argc, char **argv)
{
	if(argc==2) {
		assert(!pthread_mutex_init(&server.lock,NULL) && !pthread_cond_init(&server.changed,NULL));
		struct cnc_wifi_control *control=NULL;
		assert(!cnc_wifi_control_open(&control,argv[1],2000,event,NULL)); ping_control(control);
		char reply[4097]; size_t size=sizeof(reply); assert(!cnc_wifi_control_request(control,"INTERFACES",reply,&size));
		assert(!size); usleep(1200000); assert(cnc_wifi_control_alive(control)); ping_control(control);
		cnc_wifi_control_destroy(control); pthread_mutex_destroy(&server.lock); pthread_cond_destroy(&server.changed);
		puts("REAL_DAEMON_CASES=2"); return 0;
	}
	start_server(); int cases=0, descriptors=count_fds(), directories=count_directories();
	struct cnc_wifi_control *control=open_control(200); ping_control(control);
	assert(control->command!=control->monitor); struct stat st; assert(!stat(control->directory,&st)&&(st.st_mode&0777)==0700);
	cnc_wifi_control_destroy(control); assert(count_fds()==descriptors&&count_directories()==directories); cases++;
	control=NULL; assert(cnc_wifi_control_open(&control,"/does/not/exist",50,event,NULL)==-1&&errno==ENOENT&&!control); cases++;
	char long_path[200]; memset(long_path,'x',sizeof(long_path)-1); long_path[199]=0;
	assert(cnc_wifi_control_open(&control,long_path,50,event,NULL)==-1&&errno==ENAMETOOLONG&&!control); cases++;
	set_mode(REJECT_ATTACH); assert(cnc_wifi_control_open(&control,server.path,200,event,NULL)==-1&&errno==EACCES&&!control); cases++;
	set_mode(SILENT_ATTACH); assert(cnc_wifi_control_open(&control,server.path,50,event,NULL)==-1&&errno==ETIMEDOUT&&!control); cases++;
	set_mode(EARLY_EVENT); control=open_control(200); await(&server.events); assert(server.events==1); cnc_wifi_control_destroy(control); cases++;
	set_mode(TOO_MANY_EVENTS); assert(cnc_wifi_control_open(&control,server.path,1000,event,NULL)==-1&&errno==EOVERFLOW&&!control); cases++;
	set_mode(NORMAL);
	const char *bad[]={"BIG","NUL"}; const int errors[]={EMSGSIZE,EPROTO};
	for(unsigned int i=0;i<2;i++) { control=open_control(200); char reply[4097]; size_t size=sizeof(reply);
	assert(!cnc_wifi_control_request(control,"EMPTY",reply,&size)&&!size&&!reply[0]&&cnc_wifi_control_alive(control)); cases++;
	size=sizeof(reply);
		assert(cnc_wifi_control_request(control,bad[i],reply,&size)==-1&&errno==errors[i]&&!cnc_wifi_control_alive(control));
		assert(cnc_wifi_control_error(control)==errors[i]); cnc_wifi_control_destroy(control); cases++;
	}
	control=open_control(200); char reply[4097]; size_t size=sizeof(reply);
	assert(!cnc_wifi_control_request(control,"FAIL",reply,&size)&&!strcmp(reply,"FAIL\n")&&cnc_wifi_control_alive(control)); cnc_wifi_control_destroy(control); cases++;
	control=open_control(50); size=sizeof(reply); assert(cnc_wifi_control_request(control,"SLOW",reply,&size)==-1&&errno==ETIMEDOUT);
	pthread_mutex_lock(&server.lock); send_reply(&server.last,"late reply\n",11); pthread_mutex_unlock(&server.lock);
	size=sizeof(reply); assert(cnc_wifi_control_request(control,"PING",reply,&size)==-1&&errno==ESHUTDOWN); cnc_wifi_control_destroy(control); cases++;
	control=open_control(50); size=sizeof(reply); int64_t began=milliseconds();
	assert(cnc_wifi_control_request(control,"STORM",reply,&size)==-1&&errno==ETIMEDOUT&&milliseconds()-began<1000);
	cnc_wifi_control_destroy(control); usleep(150000); cases++;
	control=open_control(200); pthread_mutex_lock(&server.lock); int previous=server.events; pthread_mutex_unlock(&server.lock);
	size=sizeof(reply); assert(!cnc_wifi_control_request(control,"EVENT",reply,&size)&&size==13&&!memcmp(reply,"actual reply\n",13));
	for(int i=0;i<100;i++) { pthread_mutex_lock(&server.lock); int seen=server.events>previous; pthread_mutex_unlock(&server.lock); if(seen)break; usleep(1000); }
	pthread_mutex_lock(&server.lock); assert(server.events==previous+1); pthread_mutex_unlock(&server.lock);
	cnc_wifi_control_destroy(control); cases++;
	control=open_control(1000); struct request_job jobs[4];
	for(int i=0;i<4;i++) { jobs[i]=(struct request_job){.control=control,.index=i}; assert(!pthread_create(&jobs[i].thread,NULL,echo_requests,&jobs[i])); }
	for(int i=0;i<4;i++) assert(!pthread_join(jobs[i].thread,NULL)); cnc_wifi_control_destroy(control); cases++;
	control=open_control(2000); server.slow_seen=0; jobs[0]=(struct request_job){.control=control}; assert(!pthread_create(&jobs[0].thread,NULL,slow_request,&jobs[0]));
	await(&server.slow_seen); began=milliseconds(); assert(!cnc_wifi_control_stop(control)&&milliseconds()-began<1000);
	assert(!pthread_join(jobs[0].thread,NULL)&&jobs[0].result==-1&&jobs[0].error==ESHUTDOWN); cnc_wifi_control_destroy(control); cases++;
	control=open_control(200); pthread_mutex_lock(&server.lock); server.hold_event=1; server.callback_entered=server.stop_done=0;
	send_reply(&server.monitor,"<3>PINNED\n",10); pthread_mutex_unlock(&server.lock); await(&server.callback_entered);
	pthread_t stopper; assert(!pthread_create(&stopper,NULL,stop_control,control)); usleep(20000);
	pthread_mutex_lock(&server.lock); assert(!server.stop_done); assert(!access(control->directory,F_OK));
	server.hold_event=0; pthread_cond_broadcast(&server.changed); pthread_mutex_unlock(&server.lock);
	assert(!pthread_join(stopper,NULL)); cnc_wifi_control_destroy(control); cases++;
	control=open_control(200); assert(!cnc_wifi_control_stop(control)); int extra[2]; assert(!pipe2(extra,O_NONBLOCK));
	assert(!cnc_wifi_control_stop(control)&&fcntl(extra[0],F_GETFD)>=0&&fcntl(extra[1],F_GETFD)>=0);
	char byte; assert(read(extra[0],&byte,1)==-1&&errno==EAGAIN); close(extra[0]); close(extra[1]); cnc_wifi_control_destroy(control); cases++;
	int stdin_copy=dup(0); assert(stdin_copy>=0&&!close(0)); control=open_control(200); assert(control->cancel[0]==0); ping_control(control);
	cnc_wifi_control_destroy(control); assert(dup2(stdin_copy,0)==0); close(stdin_copy); cases++;
	control=open_control(50); set_mode(SILENT_PING); for(int i=0;i<2500&&cnc_wifi_control_alive(control);i++) usleep(1000);
	assert(!cnc_wifi_control_alive(control)&&cnc_wifi_control_error(control)==ETIMEDOUT); cnc_wifi_control_destroy(control); set_mode(NORMAL); cases++;
	for(int step=1;step<=14;step++) { fail_step=step; calls=0; control=NULL;
		assert(cnc_wifi_control_open(&control,server.path,200,event,NULL)==-1&&!control);
		fail_step=0; assert(count_fds()==descriptors&&count_directories()==directories);
		control=open_control(200); ping_control(control); cnc_wifi_control_destroy(control); cases++;
	}
	assert(count_fds()==descriptors&&count_directories()==directories); stop_server();
	printf("PASSED_CASES=%d\n",cases); return 0;
}
