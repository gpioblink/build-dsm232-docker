// SPDX-License-Identifier: GPL-2.0-only
/* Actual production netlink framing/transport, no socket or kernel fixtures. */
#include "wifi-channel.c"
#include <stdio.h>
int main(void)
{
 struct channel_state *state=calloc(1,sizeof(*state));int result=-1,error;
 if(!state)return 2;
 state->socket=-1;state->deadline=channel_now()+2000;
 if(!open_netlink(state))result=resolve_family(state,"nlctrl");
 error=result?errno:0;
 printf("NLCTRL_RESULT=%d ERROR=%d FAMILY=%u\n",result,error,state->family);
 if(state->socket>=0)close(state->socket);
 free(state);
 return result?1:0;
}
