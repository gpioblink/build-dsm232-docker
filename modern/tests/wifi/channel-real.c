// SPDX-License-Identifier: GPL-2.0-only
/* Real native generic-netlink controller only: no radio or scan substitute. */
#include <assert.h>
#include <stdio.h>
#include "wifi-channel.c"
int main(void)
{
 struct channel_state *state=calloc(1,sizeof(*state));assert(state);state->socket=state->if_socket=-1;state->deadline=channel_now()+2000;
 assert(!open_netlink(state));assert(!resolve_family(state,"nlctrl"));assert(state->family==GENL_ID_CTRL);
 close(state->socket);free(state);puts("REAL_NLCTRL=PASS");return 0;
}
