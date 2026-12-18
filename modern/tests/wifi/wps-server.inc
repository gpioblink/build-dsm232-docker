/* Explicit supplicant-protocol fixture, not a Wi-Fi or WPS exchange.
 * Called with the real Unix-datagram server lock held. SAVE_CONFIG writes
 * an actual temporary active file, modeling the daemon's persistence step.
 */
#include "wps-upstream.inc"
struct wps_fixture {
	int enabled, count, current, page_size, list_calls, status_calls, removes, saves;
	int reject_remove, reject_save, wrong_remove, wrong_save, changed_after, hold_list, bad_after;
	int omit_active, alloc_fail;
	const char *bad_page, *bad_status;
	int removed[4097];
	char active[256];
};
static struct wps_fixture wps;
static const char wps_config[]="ctrl_interface=/var/run/wpa_supplicant\nnetwork={\nssid=\"fixture WPS credentials\"\n}\n";
static void wps_reset(const char *active,int count,int current)
{
	pthread_mutex_lock(&server.lock);
	memset(&wps,0,sizeof(wps)); wps.enabled=1; wps.count=count; wps.current=current; wps.page_size=512;
	strcpy(wps.active,active); pthread_mutex_unlock(&server.lock);
}
static int wps_protocol(const char *command,const struct sockaddr_un *from)
{
	if(!wps.enabled) return 0;
	if(!strncmp(command,"LIST_NETWORKS LAST_ID=",22)) {
		wps.list_calls++;
		if(wps.hold_list) { server.slow_seen=1; pthread_cond_broadcast(&server.changed); return 1; }
		if(wps.bad_page&&(!wps.bad_after||wps.list_calls>=wps.bad_after)) { send_reply(from,wps.bad_page,strlen(wps.bad_page)); return 1; }
		char buffer[4096]; struct wpa_ssid *nodes=calloc(wps.count?wps.count:1,sizeof(*nodes)); assert(nodes);
		for(int i=0;i<wps.count;i++) {
			nodes[i].id=i; nodes[i].ssid=(unsigned char *)"SSID [CURRENT] \\x09 \\x00\\n";
			nodes[i].ssid_len=strlen((char *)nodes[i].ssid); nodes[i].disabled=(i!=wps.current);
			nodes[i].next=i+1<wps.count?&nodes[i+1]:NULL;
		}
		struct wpa_config configuration={.ssid=wps.count?nodes:NULL};
		struct wpa_supplicant supplicant={.conf=&configuration,.current_ssid=wps.current>=0&&wps.current<wps.count?&nodes[wps.current]:NULL};
		int n=wpa_supplicant_ctrl_iface_list_networks(&supplicant,(char *)command+14,buffer,wps.page_size);
		free(nodes);
		send_reply(from,buffer,n); return 1;
	}
	if(!strcmp(command,"STATUS")) {
		wps.status_calls++;
		if(wps.bad_status) send_reply(from,wps.bad_status,strlen(wps.bad_status));
		else { char buffer[128]; int id=wps.current+(wps.changed_after&&wps.status_calls>=wps.changed_after);
			int n=snprintf(buffer,sizeof(buffer),"wpa_state=COMPLETED\nid=%d\n",id); send_reply(from,buffer,n); }
		return 1;
	}
	if(!strncmp(command,"REMOVE_NETWORK ",15)) {
		int id=atoi(command+15); assert(id>=0&&id<4097&&id!=wps.current); wps.removes++;
		if(wps.reject_remove) send_reply(from,"FAIL\n",5);
		else if(wps.wrong_remove) send_reply(from,"WRONG\n",6);
		else { wps.removed[id]++; send_reply(from,"OK\n",3); }
		return 1;
	}
	if(!strcmp(command,"SAVE_CONFIG")) {
		wps.saves++;
		if(wps.reject_save) send_reply(from,"FAIL\n",5);
		else if(wps.wrong_save) send_reply(from,"WRONG\n",6);
		else {
			if(!wps.omit_active) { FILE *file=fopen(wps.active,"w"); assert(file);
				assert(fwrite(wps_config,1,strlen(wps_config),file)==strlen(wps_config)); assert(!fclose(file)); }
			send_reply(from,"OK\n",3);
		}
		return 1;
	}
	return 0;
}
