// SPDX-License-Identifier: GPL-2.0-only
/* Test topology only: put the actual hwsim STA in its own network namespace.
 * Reuse the production nl80211 framing/transport without syscall substitutes.
 * The child executes the guest script after the real kernel moves its wiphy. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include "wifi-channel.c"
static int move_station(pid_t child)
{
 struct channel_state *state=calloc(1,sizeof(*state));struct message message;int result=-1,error;
 if(!state)return -1;
 state->socket=-1;state->deadline=channel_now()+3000;
 state->ifindex=if_nametoindex("wlan2");
 if(!state->ifindex)goto out;
 if(open_netlink(state)||resolve_family(state,"nl80211")||get_interface(state))goto out;
 begin_message(state,&message,state->family,NL80211_CMD_SET_WIPHY_NETNS,0);
 if(put_u32(&message,NL80211_ATTR_WIPHY,state->wiphy)||put_u32(&message,NL80211_ATTR_PID,(uint32_t)child))goto out;
 result=exchange(state,&message,state->family,0,NULL,0);
out:
 error=errno;if(state->socket>=0)close(state->socket);free(state);errno=error;return result;
}
static int handshake(int fd)
{
 struct pollfd descriptor={fd,POLLIN,0};char byte=0;int ret;
 do {ret=poll(&descriptor,1,5000);}while(ret<0&&errno==EINTR);
 if(ret<=0){if(!ret)errno=ETIMEDOUT;return -1;}
 if(read(fd,&byte,1)!=1||byte!='R'){errno=EPROTO;return -1;}return 0;
}
int main(int argc,char **argv)
{
 int pair[2],status,fd;pid_t child;struct stat original;
 int manager=argc==3&&!strcmp(argv[2],"--manager");
 if(argc!=2&&!manager)return 2;
 fd=open("/proc/self/ns/net",O_RDONLY|O_CLOEXEC);
 if(fd<0||fstat(fd,&original)){perror("original network namespace");return 1;}close(fd);
 if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)){perror("namespace channel");return 1;}
 child=fork();if(child<0){perror("namespace child");return 1;}
 if(!child) {
  close(pair[0]);struct stat current;
  if(unshare(CLONE_NEWNET|(manager?CLONE_NEWNS:0))){perror("station network namespace");_exit(1);}
  fd=open("/proc/self/ns/net",O_RDONLY|O_CLOEXEC);
  if(fd<0||fstat(fd,&current)||current.st_ino==original.st_ino){perror("separate network namespace");_exit(1);}close(fd);
  if(write(pair[1],"R",1)!=1||handshake(pair[1])){perror("station namespace handoff");_exit(1);}close(pair[1]);
  if(manager) {
   const char *paths[]={"/var","/tmp","/runconfig","/cavium","/etc"};
   if(mount(NULL,"/",NULL,MS_REC|MS_PRIVATE,NULL)){perror("private manager mounts");_exit(1);}
   for(unsigned int i=0;i<sizeof(paths)/sizeof(*paths);i++)
    if(mount("manager-fixture",paths[i],"tmpfs",MS_NOSUID|MS_NODEV,"mode=0755")){perror(paths[i]);_exit(1);}
   if(mount("sysfs","/sys","sysfs",MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL)){perror("manager network sysfs");_exit(1);}
   if(mount("/manager-wpa-arm.sh","/usr/sbin/wpa_supplicant",NULL,MS_BIND,NULL)){perror("ARM supplicant dispatch");_exit(1);}
   /* The moved radio represents the board's initial single wlan0. These
    * are real netdevice ioctls, not production mode-helper substitutes. */
   struct ifreq request={0};strcpy(request.ifr_name,"wlan2");strcpy(request.ifr_newname,"wlan0");
   fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
   if(fd<0||ioctl(fd,SIOCSIFNAME,&request)){perror("manager initial interface");_exit(1);}close(fd);
   puts("CNC_VIRTUAL_MANAGER_PRIVATE_MOUNTS");
  }
  puts("CNC_VIRTUAL_NETNS_SEPARATE");fflush(stdout);
  execl("/bin/sh","sh",argv[1],(char *)NULL);perror("station script");_exit(1);
 }
 close(pair[1]);
 if(handshake(pair[0])||move_station(child)||write(pair[0],"R",1)!=1) {
  perror("move virtual station namespace");close(pair[0]);kill(child,SIGKILL);
  while(waitpid(child,&status,0)<0&&errno==EINTR){}return 1;
 }
 close(pair[0]);pid_t waited;
 do {waited=waitpid(child,&status,0);}while(waited<0&&errno==EINTR);
 return waited==child&&WIFEXITED(status)?WEXITSTATUS(status):1;
}
