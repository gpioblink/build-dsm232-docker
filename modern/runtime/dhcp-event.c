// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include "wifi-dhcp.h"
int main(int argc,char **argv)
{
 if(argc<2||argc>3)return 2;
 if(cnc_wifi_dhcp_event(argv[1],argc==3?argv[2]:NULL)){perror("DHCP configuration");return 1;}
 return 0;
}
