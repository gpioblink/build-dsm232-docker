// SPDX-License-Identifier: GPL-2.0-only
/* Execute the production AP function and station launcher in a Linux hwsim
 * guest. No netlink/ioctl/daemon response is replaced in this executable. */
#include <errno.h>
#include <fcntl.h>
#include <linux/random.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "wifi-ap.h"
#include "wifi-channel.h"
#include "wifi-mode.h"
#include "wifi-station.h"
#define AP_DEVICE "wlan1"
#define SOFTAP_CONF "/runconfig/softap.conf"
static unsigned char hostapd_flag;
#include "wifi-ap-glue.inc"
static int seed(void)
{
 struct { int entropy_count,buf_size;uint32_t bytes[8]; } info={.entropy_count=256,.buf_size=32};
 int file=open("/seed",O_RDONLY);if(file<0)return -1;
 ssize_t count=read(file,info.bytes,32);close(file);if(count!=32){errno=EIO;return -1;}
 file=open("/dev/random",O_RDWR);if(file<0)return -1;int ret=ioctl(file,RNDADDENTROPY,&info);int error=errno;close(file);errno=error;return ret;
}
int main(int argc,char **argv)
{
 int ret;
 if(argc!=2)return 2;
 if(!strcmp(argv[1],"--seed"))ret=seed();
 else if(!strcmp(argv[1],"--ap"))ret=hostapd_start(AP_DEVICE,0);
 else if(!strcmp(argv[1],"--sta"))ret=cnc_wifi_start_station("/usr/sbin/wpa_supplicant","wlan2","/runconfig/client.conf","/var/run/client.pid");
 else return 2;
 if(ret){perror("hwsim production helper");return 1;}return 0;
}
