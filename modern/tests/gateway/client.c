// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "wifi-gateway.h"
int main(int argc,char **argv)
{
 char gateway[16];
 if(argc!=2)return 2;
 int result=cnc_wifi_gateway(!strcmp(argv[1],"all")?NULL:argv[1],gateway,sizeof(gateway));
 printf("RESULT=%d ERROR=%d GATEWAY=%s\n",result,result?errno:0,gateway);
 return result?1:0;
}
