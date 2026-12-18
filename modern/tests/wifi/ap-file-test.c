// SPDX-License-Identifier: GPL-2.0-only
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
enum fault { NONE, WRITE_EINTR, WRITE_SHORT, WRITE_FAIL, WRITE_ZERO, SYNC_FAIL, CLOSE_FAIL, RENAME_FAIL };
static enum fault fault;
static int temporary_fd=-1;
static int temp(char *path) { return temporary_fd=mkstemp(path); }
static ssize_t output(int fd,const void *data,size_t size)
{
 if(fd==temporary_fd) {
  if(fault==WRITE_EINTR) { fault=NONE; errno=EINTR; return -1; }
  if(fault==WRITE_SHORT&&size>3)size=3;
  if(fault==WRITE_FAIL) { errno=ENOSPC; return -1; }
  if(fault==WRITE_ZERO)return 0;
 }
 return write(fd,data,size);
}
static int synchronize(int fd) { if(fault==SYNC_FAIL) { errno=EIO; return -1; } return fsync(fd); }
static int shut(int fd) { int ret=close(fd); if(fd==temporary_fd&&fault==CLOSE_FAIL) { errno=EIO; return -1; } return ret; }
static int publish(const char *from,const char *to) { if(fault==RENAME_FAIL) { errno=EACCES; return -1; } return rename(from,to); }
#define mkstemp temp
#define write output
#define fsync synchronize
#define close shut
#define rename publish
#include "wifi-ap.c"
#undef mkstemp
#undef write
#undef fsync
#undef close
#undef rename
static void put(const char *path,const char *text)
{ FILE *file=fopen(path,"w"); assert(file); assert(fwrite(text,1,strlen(text),file)==strlen(text)); assert(!fclose(file)); }
static void read_config(char *text,size_t size)
{ FILE *file=fopen("softap.conf","r"); assert(file); size_t n=fread(text,1,size-1,file); text[n]=0; assert(!fclose(file)); }
static void clean(void)
{ DIR *d=opendir("."); assert(d); struct dirent *e; while((e=readdir(d)))assert(!strstr(e->d_name,"softap.conf.")); assert(!closedir(d)); }
static void retained(void)
{ char text[1024]; read_config(text,sizeof(text)); assert(!strcmp(text,"previous AP config\n")); clean(); }
static int child(int argc,char **argv)
{
 assert(argc==6&&!strcmp(argv[1],"-t")&&!strcmp(argv[2],"softap.conf")&&!strcmp(argv[3],"-B")&&!strcmp(argv[4],"-P"));
 const char *guard=getenv("CNC_TEST_GUARD_FD"); assert(guard); assert(fcntl(atoi(guard),F_GETFD)==-1&&errno==EBADF);
 if(!strcmp(argv[5],"failure.pid"))return 41;
 if(!strcmp(argv[5],"signal.pid"))raise(SIGTERM);
 put(argv[5],"initialized only\n"); return 0;
}
int main(int argc,char **argv)
{
 if(argc>1&&!strcmp(argv[1],"-t"))return child(argc,argv);
 char directory[]="/tmp/cnc-ap-file-XXXXXX",text[1024]; assert(mkdtemp(directory)&&!chdir(directory)); int cases=0;
 const char *valid[]={"02:11:22:33:aa:bc","02:11:22:33:AA:BC\n","02:11:22:33:aa:bc\r\n"};
 for(unsigned int i=0;i<3;i++) {
  put("address",valid[i]); assert(!cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",6)); read_config(text,sizeof(text));
  assert(strstr(text,"ssid=G-cluster_AABC\n")&&strstr(text,"driver=nl80211\n")&&strstr(text,"interface=wlan1\n"));
  assert(strstr(text,"max_num_sta=5\n")&&strstr(text,"ignore_broadcast_ssid=0\n")); struct stat st; assert(!stat("softap.conf",&st)&&(st.st_mode&0777)==0600); clean(); cases++;
 }
 put("softap.conf","previous AP config\n");
 const char *invalid[]={"", "02112233aabc\n", "00:00:00:00:00:00\n", "ff:ff:ff:ff:ff:ff\n", "01:11:22:33:aa:bc\n", "02:11:22:33:aa:ZZ\n", "02:11:22:33:aa:bc\nssid=other", "02:11:22:33:aa:bc extra", " 02:11:22:33:aa:bc", "02:11:22:33:aa:bc \n"};
 for(unsigned int i=0;i<sizeof(invalid)/sizeof(*invalid);i++) { put("address",invalid[i]); assert(cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",6)==-1&&errno==EINVAL); retained(); cases++; }
 char long_mac[4096]; memset(long_mac,'A',sizeof(long_mac)-1); long_mac[4095]=0; put("address",long_mac);
 assert(cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",6)==-1&&errno==EINVAL); retained(); cases++;
 assert(!unlink("address")); assert(cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",6)==-1&&errno==ENOENT); retained(); cases++;
 assert(!mkfifo("address",0600)); assert(cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",6)==-1&&errno==EINVAL); retained(); assert(!unlink("address")); cases++;
 assert(!mkdir("address",0700)); assert(cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",6)==-1&&errno==EINVAL); retained(); assert(!rmdir("address")); cases++;
 put("address",valid[0]);
 for(int channel=1;channel<=13;channel++) { assert(!cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",channel)); read_config(text,sizeof(text)); char line[32]; snprintf(line,sizeof(line),"channel=%d\n",channel); assert(strstr(text,line)); cases++; }
 put("softap.conf","previous AP config\n");
 for(int channel=0;channel<=14;channel+=14) { assert(cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",channel)==-1&&errno==EINVAL); retained(); cases++; }
 const char *bad_names[]={"", "wlan1\nssid=bad", "wlan1;true", "path/name", "1234567890123456"};
 for(unsigned int i=0;i<sizeof(bad_names)/sizeof(*bad_names);i++) { assert(cnc_wifi_prepare_ap_config("softap.conf",bad_names[i],"address",6)==-1&&errno==EINVAL); retained(); cases++; }
 for(fault=WRITE_EINTR;fault<=RENAME_FAIL;) {
  enum fault chosen=fault; temporary_fd=-1; int ret=cnc_wifi_prepare_ap_config("softap.conf","wlan1","address",6);
  if(chosen<=WRITE_SHORT) { assert(!ret); put("softap.conf","previous AP config\n"); }
  else assert(ret==-1);
  retained(); fault=chosen+1; cases++;
 }
 fault=NONE;
 assert(cnc_wifi_prepare_ap_config("missing/softap.conf","wlan1","address",6)==-1&&errno==ENOENT); retained(); cases++;
 assert(cnc_wifi_prepare_ap_config(NULL,"wlan1","address",6)==-1&&errno==EINVAL); retained(); cases++;
 int guard=socket(AF_UNIX,SOCK_DGRAM,0); assert(guard>=0); char number[32]; snprintf(number,sizeof(number),"%d",guard); assert(!setenv("CNC_TEST_GUARD_FD",number,1));
 assert(!cnc_wifi_start_hostapd("/proc/self/exe","softap.conf","success.pid")); assert(!access("success.pid",F_OK)); cases++;
 assert(cnc_wifi_start_hostapd("/proc/self/exe","softap.conf","failure.pid")==-1&&errno==EIO); cases++;
 assert(cnc_wifi_start_hostapd("/proc/self/exe","softap.conf","signal.pid")==-1&&errno==EIO); cases++;
 assert(cnc_wifi_start_hostapd("/missing","softap.conf","success.pid")==-1&&errno==EIO); cases++;
 assert(cnc_wifi_start_hostapd("/proc/self/exe","softap.conf","")==-1&&errno==EINVAL); cases++;
 assert(!close(guard)&&!unsetenv("CNC_TEST_GUARD_FD")); int status; assert(waitpid(-1,&status,WNOHANG)==-1&&errno==ECHILD); clean(); cases++;
 assert(!unlink("softap.conf")&&!unlink("address")&&!unlink("success.pid")&&!chdir("/")&&!rmdir(directory));
 printf("PASSED_CASES=%d\n",cases); return 0;
}
