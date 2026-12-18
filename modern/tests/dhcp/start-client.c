// SPDX-License-Identifier: GPL-2.0-only
/* Real production DHCP startup/ticket and checked command transport. The
 * isolated guest supplies the actual SDK ARM client, hook and real network. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wifi-dhcp.h"
#include "wifi-mode.h"
#include "command-control.h"
#include "command-protocol.h"
static struct cnc_command_control *control;
static char ticket[256];
static int cleanups;
static int execute(char *command)
{
 int status;sscanf(command,"CNC_DHCP_STATUS=%255s",ticket);
 int result=cnc_command_request(control,command,CNC_COMMAND_TIMEOUT,&status),error=errno;
 printf("DHCP_COMMAND_RESULT=%d ERROR=%d STATUS=%d\n",result,result?error:0,status);fflush(stdout);
 errno=error;return result;
}
static int stop(void){cleanups++;return cnc_wifi_stop_dhcp();}
int main(int argc,char **argv)
{
 if(argc!=2)return 2;
 if(!strcmp(argv[1],"--stop")) {
  int result=cnc_wifi_stop_dhcp(),error=errno;
  printf("DHCP_STOP_RESULT=%d ERROR=%d\n",result,result?error:0);return result?1:0;
 }
 if(cnc_command_open(&control,CNC_COMMAND_PORT))return 1;
 int result=cnc_wifi_dhcp_start(argv[1],6,execute,stop),error=errno;
 cnc_command_destroy(control);
 int retired=ticket[0]&&access(ticket,F_OK)==-1&&errno==ENOENT;
 printf("DHCP_START_RESULT=%d ERROR=%d CLEANUPS=%d RETIRED=%d\n",result,result?error:0,cleanups,retired);
 return result?1:0;
}
