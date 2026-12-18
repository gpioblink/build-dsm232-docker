// SPDX-License-Identifier: GPL-2.0-only
/* Complete startup ticket/event implementation. Network addresses/ioctls and
 * command execution are explicit fixtures; files, FIFOs, signals, locks,
 * cancellation and descriptor cleanup are real Linux operations. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "wifi-gateway.h"
static char resolver_path[160],server_path[160],ui_path[160],ticket_path[256];
static int ui_reader=-1,broken_reader,phase,fault,calls,socket_error,ioctl_error,ioctl_calls,link_up=1;
static struct in_addr actual_address,actual_mask;
static const char *actual_gateway="192.0.2.1";
static int fail(void){if(fault&&++calls==fault){errno=EIO;return 1;}return 0;}
static int test_mkostemp(char *path,int flags){return fail()?-1:mkostemp(path,flags);}
static int test_chmod(int fd,mode_t mode){return fail()?-1:fchmod(fd,mode);}
static ssize_t test_write(int fd,const void *data,size_t size)
{
 if(broken_reader) {
  struct stat status;assert(!fstat(fd,&status));
  if(S_ISFIFO(status.st_mode)){assert(ui_reader>=0);close(ui_reader);ui_reader=-1;broken_reader=0;}
 }
 return fail()?-1:write(fd,data,size);
}
static int test_sync(int fd){return fail()?-1:fsync(fd);}
static int test_close(int fd){int ret=close(fd);return fail()?-1:ret;}
static int test_rename(const char *from,const char *to){return fail()?-1:rename(from,to);}
static int test_socket(int domain,int type,int protocol)
{assert(domain==AF_INET&&type==(SOCK_DGRAM|SOCK_CLOEXEC)&&!protocol);if(socket_error){errno=ENFILE;return -1;}return open("/dev/null",O_RDONLY|O_CLOEXEC);}
static int test_ioctl(int fd,unsigned long operation,struct ifreq *request)
{
 assert(fd>=0&&!strcmp(request->ifr_name,"wlan0"));ioctl_calls++;
 if(ioctl_error&&ioctl_calls==ioctl_error){errno=ENODEV;return -1;}
 if(operation==SIOCGIFFLAGS)request->ifr_flags=link_up?IFF_UP:0;
 else if(operation==SIOCGIFADDR){struct sockaddr_in address={.sin_family=AF_INET,.sin_addr=actual_address};memcpy(&request->ifr_addr,&address,sizeof(address));}
 else {assert(operation==SIOCGIFNETMASK);struct sockaddr_in mask={.sin_family=AF_INET,.sin_addr=actual_mask};memcpy(&request->ifr_netmask,&mask,sizeof(mask));}
 return 0;
}
static int test_gateway(const char *interface,char *output,size_t capacity)
{assert(!strcmp(interface,"wlan0")&&capacity>=16);strcpy(output,actual_gateway);return 0;}
#define CNC_DHCP_TICKET "/tmp/cnc-dhcp-ticket-XXXXXX"
#define CNC_DHCP_RESOLV resolver_path
#define CNC_DHCP_SERVER server_path
#define CNC_DHCP_UI ui_path
#define CNC_DHCP_UI_MS 40
#define mkostemp test_mkostemp
#define fchmod test_chmod
#define write test_write
#define fsync test_sync
#define close test_close
#define rename test_rename
#define socket test_socket
#define ioctl test_ioctl
#define cnc_wifi_gateway test_gateway
#include "wifi-dhcp.c"
#undef mkostemp
#undef fchmod
#undef write
#undef fsync
#undef close
#undef rename
#undef socket
#undef ioctl
#undef cnc_wifi_gateway
static int executions,stops;
static pthread_mutex_t gate=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed=PTHREAD_COND_INITIALIZER;
static int executing;
static int descriptors(void)
{DIR *d=opendir("/proc/self/fd");assert(d);int n=0;while(readdir(d))n++;closedir(d);return n;}
static void save(const char *path,const char *text)
{int fd=open(path,O_CREAT|O_TRUNC|O_WRONLY,0600);assert(fd>=0);size_t size=strlen(text);assert(write(fd,text,size)==(ssize_t)size&&!close(fd));}
static void drain(void)
{if(ui_reader<0)return;char text[1024];while(read(ui_reader,text,sizeof(text))>0){}}
static void defaults(void)
{
 assert(!setenv("interface","wlan0",1)&&!setenv("CNC_DHCP_INTERFACE","wlan0",1));
 assert(!setenv("ip","192.0.2.10",1)&&!setenv("subnet","255.255.255.0",1));
 assert(!setenv("router","192.0.2.1",1)&&!setenv("dns","192.0.2.53 198.51.100.53",1));
 assert(!setenv("domain","example.test",1)&&!setenv("serverid","192.0.2.1",1));
 assert(!setenv("CNC_DHCP_STATUS","",1));
 assert(inet_pton(AF_INET,"192.0.2.10",&actual_address)==1&&inet_pton(AF_INET,"255.255.255.0",&actual_mask)==1);
 actual_gateway="192.0.2.1";link_up=1;fault=calls=socket_error=ioctl_error=ioctl_calls=executions=stops=phase=0;
 drain();assert(!cnc_wifi_dhcp_event("dns",NULL)&&!cnc_wifi_dhcp_event("server",NULL));
}
static int stop(void){stops++;return 0;}
static int execute(char *command)
{
 char expected[512];executions++;
 assert(sscanf(command,"CNC_DHCP_STATUS=%255s",ticket_path)==1);
 snprintf(expected,sizeof(expected),"CNC_DHCP_STATUS=%s CNC_DHCP_INTERFACE=wlan0 udhcpc -n -t6 -p /var/run/udhcpc.pid -i wlan0 -s /dlink/udhcp_script/udhcpc.script",ticket_path);
 assert(!strcmp(command,expected));assert(!setenv("CNC_DHCP_STATUS",ticket_path,1));
 struct stat status;assert(!stat(ticket_path,&status)&&(status.st_mode&0777)==0600&&!status.st_size);
 if(phase==1){errno=ECONNREFUSED;return -1;}
 if(phase==2)return 0; // SDK client exit zero, no completion from its hook.
 if(phase==3){assert(!cnc_wifi_dhcp_event("fail",NULL));return 0;}
 if(phase==20){pthread_mutex_lock(&gate);executing=1;pthread_cond_broadcast(&changed);pthread_mutex_unlock(&gate);usleep(20000);}
 int ret=cnc_wifi_dhcp_event("commit",phase==4?"renew":"bound");
 if(phase>=10&&phase<=12){assert(ret==-1);return 0;} // Ignored hook failure.
 assert(!ret);
 int fd=open(ticket_path,O_RDWR|O_CLOEXEC);assert(fd>=0);
 unsigned char record[DHCP_RECORD];assert(pread(fd,record,sizeof(record),0)==sizeof(record));
 if(phase==5)record[0]^=1;
 if(phase==6){assert(!ftruncate(fd,12));close(fd);return 0;}
 if(phase==7){assert(pwrite(fd,"x",1,DHCP_RECORD)==1);close(fd);return 0;}
 if(phase==8)record[16]='x';
 if(phase==9)dhcp_put32(record+12,5000);
 if(phase==13)dhcp_put32(record+8,3);
 if(phase==14)dhcp_put32(record+44,2);
 if(phase==19)assert(!fchmod(fd,0666));
 if(phase==21)memset(record+32,0,4);
 if(phase==22){record[36]=255;record[37]=0;record[38]=255;record[39]=0;}
 if(phase==23)memset(record+40,0,4);
 if(phase==24)dhcp_put32(record+44,0);
 assert(pwrite(fd,record,sizeof(record),0)==sizeof(record)&&!close(fd));
 if(phase==15)actual_address.s_addr=htonl(0xc0000214);
 if(phase==16)actual_mask.s_addr=htonl(0xffff0000);
 if(phase==17)actual_gateway="192.0.2.99";
 if(phase==18)link_up=0;
 return 0;
}
static void start(int error)
{
 int before=descriptors();errno=0;
 int ret=cnc_wifi_dhcp_start("wlan0",6,execute,stop);
 if(error)assert(ret==-1&&errno==error);else assert(!ret);
 assert(executions==1&&stops==!!error);assert(access(ticket_path,F_OK)==-1&&errno==ENOENT);
 assert(descriptors()==before-(phase==12));drain();
}
static void *start_thread(void *unused)
{(void)unused;cnc_wifi_dhcp_start("wlan0",6,execute,stop);return NULL;}
int main(void)
{
 char directory[]="/tmp/cnc-dhcp-test-XXXXXX";assert(mkdtemp(directory));
 snprintf(resolver_path,sizeof(resolver_path),"%s/resolv",directory);snprintf(server_path,sizeof(server_path),"%s/server",directory);snprintf(ui_path,sizeof(ui_path),"%s/ui",directory);
 assert(!mkfifo(ui_path,0600));ui_reader=open(ui_path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);assert(ui_reader>=0);
 int base=descriptors(),cases=0;defaults();
 char resolver_text[128]={0};int resolver_fd=open(resolver_path,O_RDONLY);
 const char *expected_resolver="search example.test\nnameserver 192.0.2.53\nnameserver 198.51.100.53\n";
 assert(resolver_fd>=0&&read(resolver_fd,resolver_text,sizeof(resolver_text))==(ssize_t)strlen(expected_resolver)&&!strcmp(resolver_text,expected_resolver)&&!close(resolver_fd));
 const char *invalid_interfaces[]={NULL,"","a;id","x y","wlan0\n","0123456789012345"};
 for(unsigned int i=0;i<sizeof(invalid_interfaces)/sizeof(*invalid_interfaces);i++){assert(cnc_wifi_dhcp_start(invalid_interfaces[i],6,execute,stop)==-1&&errno==EINVAL);cases++;}
 assert(cnc_wifi_dhcp_start("wlan0",0,execute,stop)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_dhcp_start("wlan0",21,execute,stop)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_dhcp_start("wlan0",6,NULL,stop)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_dhcp_start("wlan0",6,execute,NULL)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_dhcp_event(NULL,NULL)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_dhcp_event("unknown",NULL)==-1&&errno==EINVAL);cases++;
 assert(cnc_wifi_dhcp_event("commit","config")==-1&&errno==EINVAL);cases++;
 start(0);cases++;defaults();phase=4;start(0);cases++;
 static const struct {int phase,error;} failures[]={
 {1,ECONNREFUSED},{2,ENODATA},{3,EIO},{5,EPROTO},{6,ENODATA},{7,ENODATA},{8,EPROTO},{9,EPROTO},{13,EPROTO},{14,EPROTO},
 {15,EADDRNOTAVAIL},{16,EADDRNOTAVAIL},{17,ENETUNREACH},{18,ENETDOWN},{19,EINVAL},{21,EPROTO},{22,EPROTO},{23,EPROTO},{24,EPROTO}};
 for(unsigned int i=0;i<sizeof(failures)/sizeof(*failures);i++){defaults();phase=failures[i].phase;start(failures[i].error);cases++;}
 for(int point=1;point<=2;point++){defaults();fault=point;calls=0;assert(cnc_wifi_dhcp_start("wlan0",6,execute,stop)==-1&&errno==EIO&&!executions&&!stops);fault=0;assert(descriptors()==base);cases++;}
 const char *invalid[][2]={{"interface","evil;name"},{"CNC_DHCP_INTERFACE","other"},{"ip","0.0.0.0"},{"ip","0.1.2.3"},{"ip","224.1.2.3"},{"ip","255.255.255.255"},{"ip","192.0.2.0"},{"ip","192.0.2.255"},{"ip","010.0.0.1"},{"subnet","255.0.255.0"},{"subnet","garbage"},{"router","192.0.2.1\nnet_status 1"},{"router","0.0.0.0"},{"dns","192.0.2.1;id"},{"domain","example\nnameserver 203.0.113.1"},{"serverid","evil"}};
 for(unsigned int i=0;i<sizeof(invalid)/sizeof(*invalid);i++){defaults();assert(!setenv(invalid[i][0],invalid[i][1],1));assert(cnc_wifi_dhcp_event("check",NULL)==-1);cases++;}
 defaults();char big[300];memset(big,'a',sizeof(big)-1);big[sizeof(big)-1]=0;setenv("domain",big,1);assert(cnc_wifi_dhcp_event("check",NULL)==-1);cases++;
 defaults();setenv("router","1.1.1.1 2.2.2.2 3.3.3.3 4.4.4.4 5.5.5.5 6.6.6.6 7.7.7.7 8.8.8.8 9.9.9.9",1);assert(cnc_wifi_dhcp_event("check",NULL)==-1);cases++;
 defaults();setenv("domain","home_lan.example",1);setenv("ip","192.0.2.0",1);setenv("subnet","255.255.255.254",1);assert(!cnc_wifi_dhcp_event("check",NULL));cases++;
 defaults();setenv("subnet","255.255.255.255",1);assert(!cnc_wifi_dhcp_event("check",NULL));cases++;
 defaults();setenv("router","",1);setenv("dns","",1);setenv("domain","",1);actual_gateway="";assert(!cnc_wifi_dhcp_event("dns",NULL));start(0);cases++;
 // Every failure before atomic DNS publication retains the previous file.
 for(int point=1;point<=6;point++) {
  defaults();save(resolver_path,"retain DNS\n");fault=point;calls=0;assert(cnc_wifi_dhcp_event("dns",NULL)==-1&&errno==EIO);fault=0;
  char text[32]={0};int fd=open(resolver_path,O_RDONLY);assert(fd>=0&&read(fd,text,sizeof(text))==11&&!strcmp(text,"retain DNS\n")&&!close(fd));cases++;
 }
 defaults();save(resolver_path,"wrong DNS\n");phase=10;start(EIO);cases++;
 defaults();unlink(resolver_path);assert(!mkfifo(resolver_path,0600));phase=10;start(EINVAL);unlink(resolver_path);cases++;
 defaults();socket_error=1;phase=10;start(ENFILE);cases++;
 for(int point=1;point<=3;point++){defaults();ioctl_error=point;phase=10;start(ENODEV);cases++;}
 defaults();close(ui_reader);ui_reader=-1;phase=11;start(ETIMEDOUT);cases++;ui_reader=open(ui_path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);assert(ui_reader>=0);
 defaults();close(ui_reader);ui_reader=-1;unlink(ui_path);save(ui_path,"preserve");phase=11;start(EINVAL);unlink(ui_path);assert(!mkfifo(ui_path,0600));ui_reader=open(ui_path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);assert(ui_reader>=0);cases++;
 defaults();int fill=open(ui_path,O_WRONLY|O_NONBLOCK|O_CLOEXEC);assert(fill>=0);char block[1024]={0};while(write(fill,block,sizeof(block))>0){}assert(errno==EAGAIN);phase=11;start(ETIMEDOUT);close(fill);cases++;
 defaults();broken_reader=1;phase=12;start(EPIPE);assert(ui_reader==-1);ui_reader=open(ui_path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);assert(ui_reader>=0);cases++;
 // A previously pending SIGPIPE must not be consumed by this writer's cleanup.
 defaults();sigset_t blocked,previous,pending;sigemptyset(&blocked);sigaddset(&blocked,SIGPIPE);assert(!pthread_sigmask(SIG_BLOCK,&blocked,&previous));raise(SIGPIPE);
 broken_reader=1;phase=12;start(EPIPE);assert(!sigpending(&pending)&&sigismember(&pending,SIGPIPE));struct timespec zero={0};assert(sigtimedwait(&blocked,NULL,&zero)==SIGPIPE);assert(!pthread_sigmask(SIG_SETMASK,&previous,NULL));ui_reader=open(ui_path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);assert(ui_reader>=0);cases++;
 defaults();int saved=dup(0);assert(saved>=0&&!close(0));start(0);assert(dup2(saved,0)==0&&!close(saved));cases++;
 defaults();int saved_event=dup(0);assert(saved_event>=0&&!close(0));assert(!cnc_wifi_dhcp_event("commit","bound"));assert(dup2(saved_event,0)==0&&!close(saved_event));drain();cases++;
 defaults();phase=20;executing=0;pthread_t thread;assert(!pthread_create(&thread,NULL,start_thread,NULL));
 pthread_mutex_lock(&gate);while(!executing)pthread_cond_wait(&changed,&gate);pthread_mutex_unlock(&gate);
 assert(!pthread_cancel(thread));void *result;assert(!pthread_join(thread,&result)&&result==PTHREAD_CANCELED);assert(access(ticket_path,F_OK)==-1&&errno==ENOENT);drain();assert(descriptors()==base);cases++;
 defaults();setenv("CNC_DHCP_STATUS",ticket_path,1);assert(!cnc_wifi_dhcp_event("commit","renew")&&access(ticket_path,F_OK)==-1&&errno==ENOENT);drain();cases++;
 defaults();char alias[200];snprintf(alias,sizeof(alias),"%s/alias",directory);save(server_path,"preserve");assert(!symlink(server_path,alias));setenv("CNC_DHCP_STATUS",alias,1);assert(cnc_wifi_dhcp_event("commit","bound")==-1&&errno==ELOOP);assert(!unlink(alias));drain();cases++;
 defaults();assert(!link(server_path,alias));assert(!chmod(server_path,0600));setenv("CNC_DHCP_STATUS",alias,1);assert(cnc_wifi_dhcp_event("commit","bound")==-1&&errno==EINVAL);assert(!unlink(alias));drain();cases++;
 defaults();setenv("CNC_DHCP_STATUS",ui_path,1);assert(cnc_wifi_dhcp_event("commit","bound")==-1&&errno==EINVAL);drain();cases++;
 defaults();close(ui_reader);assert(!unlink(ui_path)&&!unlink(resolver_path)&&!unlink(server_path)&&!rmdir(directory));
 assert(descriptors()==base-1);printf("DHCP_CASES=%d\n",cases);return 0;
}
