// SPDX-License-Identifier: GPL-2.0-only
/* Complete prepared SDK manager plus actual control/file helpers. UI commands,
 * route lookup, WPS presence and raw-ICMP work are explicit fixtures. */
struct sockaddr_un;
static int wps_protocol(const char *,const struct sockaddr_un *);
#define CONTROL_SERVER_HOOK wps_protocol
#define SERVER_NAME "wlan0"
#define main transport_test_main
#include "control-test.c"
#undef main
#include "wps-server.inc"
#include "wlanmgr.h"
#include <stdatomic.h>
static char test_control_dir[128], test_saved[256], test_active[256], test_wps_flag[256], test_wps_connect[256];
static pthread_mutex_t fixture_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fixture_changed=PTHREAD_COND_INITIALIZER;
static int network_notices, ping_workers, ping_exits, hold_notice, notice_entered, sdk_stopped;
#undef SAVED_CONF
#undef STA_CONF
#define WPS_FLAG test_wps_flag
#define WPS_CONNECT test_wps_connect
#define SAVED_CONF test_saved
#define STA_CONF test_active
#define CNC_WPA_CONTROL_DIR test_control_dir
#define CNC_WPA_TIMEOUT_MS 100
static int command_failure,dhcp_stops,dhcp_commands,route_queries,route_deletes;
#include "wifi-mode.h"
static int fixture_stop_dhcp(void)
{
	pthread_mutex_lock(&fixture_lock);dhcp_stops++;int failed=command_failure==3;pthread_mutex_unlock(&fixture_lock);
	if(failed){errno=EIO;return -1;}return 0;
}
static int fixture_stat(const char *path, struct stat *status)
{
	if(!strncmp(path,"/var/wps",8)) { errno=ENOENT; return -1; }
	return stat(path,status);
}
static void fixture_sleep(unsigned int seconds) { (void)seconds; usleep(1000); }
static void fixture_usleep(unsigned int duration) { (void)duration; }
#define stat(path,status) fixture_stat(path,status)
#define sleep fixture_sleep
#define usleep fixture_usleep
#define main sdk_main
#define cnc_wifi_stop_dhcp fixture_stop_dhcp
#define cnc_wifi_dhcp_start fixture_dhcp_start
#include "wlanmgr.c"
#undef cnc_wifi_stop_dhcp
#undef cnc_wifi_dhcp_start
#undef main
#undef stat
#undef sleep
#undef usleep
int mysystem(char *command)
{
	int failed=0;
	pthread_mutex_lock(&fixture_lock);
	if(strstr(command,"echo network_connect ")) {
		network_notices++; notice_entered=1; pthread_cond_broadcast(&fixture_changed);
		struct timespec until; assert(!clock_gettime(CLOCK_REALTIME,&until)); until.tv_sec+=3;
		while(hold_notice) assert(!pthread_cond_timedwait(&fixture_changed,&fixture_lock,&until));
		failed=command_failure==1;
	}
	if(strstr(command,"udhcpc -")){dhcp_commands++;failed=command_failure==2;}
	if(strstr(command,"route del default gateway ")){route_deletes++;failed=command_failure==5;}
	pthread_mutex_unlock(&fixture_lock);
	if(failed){errno=EIO;return -1;}return 0;
}
int fixture_dhcp_start(const char *interface,unsigned int retries,int (*execute)(char *),int (*stop)(void))
{
 assert(!strcmp(interface,STA_DEVICE)&&retries==6&&execute==mysystem&&stop==fixture_stop_dhcp);
 int ret=execute("udhcpc -fixture");
 pthread_mutex_lock(&fixture_lock);int failed=command_failure==6;pthread_mutex_unlock(&fixture_lock);
 if(ret||failed){(void)stop();errno=failed?ENODATA:EIO;return -1;}return 0;
}
int cnc_wifi_gateway(const char *interface,char *destination,size_t capacity)
{
 assert(interface&&!strcmp(interface,STA_DEVICE)&&capacity>=INET_ADDRSTRLEN);*destination=0;
 pthread_mutex_lock(&fixture_lock);route_queries++;int failure=command_failure;pthread_mutex_unlock(&fixture_lock);
 if(failure==4){errno=ETIMEDOUT;return -1;}
 if(failure==5)strcpy(destination,"192.0.2.1");
 return 0;
}
static void ping_finished(void *unused)
{
	(void)unused; pthread_mutex_lock(&fixture_lock); ping_exits++; pthread_cond_broadcast(&fixture_changed); pthread_mutex_unlock(&fixture_lock);
}
static void *fixture_ping_task(void *unused)
{
	(void)unused; pthread_cleanup_push(ping_finished,NULL);
	pthread_mutex_lock(&fixture_lock); ping_workers++; pthread_cond_broadcast(&fixture_changed); pthread_mutex_unlock(&fixture_lock);
	for(;;) usleep(10000);
	pthread_cleanup_pop(1); return NULL;
}
struct cnc_wifi_ping { pthread_t worker; };
int cnc_wifi_ping_open(struct cnc_wifi_ping **result,const char *interface,const char *address,unsigned int interval,unsigned int timeout)
{
 assert(!strcmp(interface,STA_DEVICE)&&!address&&interval==30000&&timeout==2000);
 struct cnc_wifi_ping *control=calloc(1,sizeof(*control));assert(control);
 assert(!pthread_create(&control->worker,NULL,fixture_ping_task,NULL));*result=control;return 0;
}
int cnc_wifi_ping_destroy(struct cnc_wifi_ping *control)
{
 assert(control);assert(!pthread_cancel(control->worker)&&!pthread_join(control->worker,NULL));free(control);return 0;
}
static void save(const char *path,const char *text)
{
	FILE *file=fopen(path,"w"); assert(file); assert(fwrite(text,1,strlen(text),file)==strlen(text)); assert(!fclose(file));
}
static void clean_session(void)
{
	wpa_stop(); assert(!wpa_control&&!wpa_references&&!wpa_worker_started&&!ping_started&&!wpa_is_active());
	unlink(test_saved); unlink(test_active); unlink(test_wps_flag); unlink(test_wps_connect);
	pthread_mutex_lock(&server.lock); wps.enabled=0; pthread_mutex_unlock(&server.lock);
	pthread_mutex_lock(&fixture_lock); network_notices=ping_workers=ping_exits=command_failure=dhcp_stops=dhcp_commands=route_queries=route_deletes=0; pthread_mutex_unlock(&fixture_lock);
}
static void wait_fixture(int *value)
{
	struct timespec until; assert(!clock_gettime(CLOCK_REALTIME,&until)); until.tv_sec+=3;
	pthread_mutex_lock(&fixture_lock); while(!*value) assert(!pthread_cond_timedwait(&fixture_changed,&fixture_lock,&until)); pthread_mutex_unlock(&fixture_lock);
}
static void wait_inactive(void)
{ for(int i=0;i<3000&&wpa_is_active();i++) usleep(1000); assert(!wpa_is_active()); }
static void *sdk_command(void *argument)
{
	struct request_job *job=argument; job->result=wpa_send_cmd(WPA_CMD_STATUS); job->error=errno; return NULL;
}
static void *sdk_connect(void *unused) { (void)unused; wpa_connected(NULL); return NULL; }
static void *sdk_stop(void *unused)
{
	(void)unused; wpa_stop(); pthread_mutex_lock(&fixture_lock); sdk_stopped=1; pthread_cond_broadcast(&fixture_changed); pthread_mutex_unlock(&fixture_lock); return NULL;
}
int main(void)
{
	start_server(); strcpy(test_control_dir,server.directory);
	snprintf(test_saved,sizeof(test_saved),"%s/saved.conf",server.directory);
	snprintf(test_active,sizeof(test_active),"%s/sta.conf",server.directory);
	snprintf(test_wps_flag,sizeof(test_wps_flag),"%s/wps_flag",server.directory);
	snprintf(test_wps_connect,sizeof(test_wps_connect),"%s/wps_connect",server.directory);
	wifimode=1; firstboot=1; int descriptors=count_fds(),cases=0;
	char unavailable[128]; strcpy(unavailable,test_control_dir); strcpy(test_control_dir,"/does/not/exist");
	assert(wpa_start(STA_DEVICE)==-1&&!wpa_is_active()&&!wpa_control); strcpy(test_control_dir,unavailable); clean_session(); cases++;
	set_mode(REJECT_ATTACH); assert(wpa_start(STA_DEVICE)==-1&&errno==EACCES&&!wpa_control); clean_session(); cases++;
	set_mode(BAD_PING); assert(wpa_start(STA_DEVICE)==-1&&errno==EPROTO&&!wpa_control); clean_session(); cases++;
	set_mode(NORMAL); pthread_mutex_lock(&server.lock); strcpy(server.status,"FAIL\n"); pthread_mutex_unlock(&server.lock);
	assert(wpa_start(STA_DEVICE)==-1&&errno==EPROTO&&!wpa_control); clean_session(); cases++;
	pthread_mutex_lock(&server.lock); strcpy(server.status,"malformed\n"); pthread_mutex_unlock(&server.lock);
	assert(wpa_start(STA_DEVICE)==-1&&errno==EPROTO&&!wpa_control); clean_session(); cases++;
	pthread_mutex_lock(&server.lock); strcpy(server.status,"wpa_state=AUTHENTICATING\n"); pthread_mutex_unlock(&server.lock);
	assert(!wpa_start(STA_DEVICE)&&wpa_is_active()&&current_wpa_state==WPA_UNKNOWN); clean_session(); cases++;
	pthread_mutex_lock(&server.lock); strcpy(server.status,"wpa_state=DISCONNECTED\n"); pthread_mutex_unlock(&server.lock);
	assert(!wpa_start(STA_DEVICE)&&wpa_is_active()); assert(wpa_start(STA_DEVICE)==-1&&errno==EBUSY&&wpa_is_active()); clean_session(); cases++;
	save(test_saved,"ctrl_interface=/var/run/wpa_supplicant\nnetwork={\nssid=\"fixture\"\n}\n");
	pthread_mutex_lock(&server.lock); strcpy(server.status,"wpa_state=COMPLETED\n"); pthread_mutex_unlock(&server.lock);
	assert(!wpa_start(STA_DEVICE));
	for(int i=0;i<100;i++) { pthread_mutex_lock(&server.lock); int seen=server.reconfigures; pthread_mutex_unlock(&server.lock); if(seen)break; usleep(1000); }
	wait_fixture(&ping_workers);
	FILE *file=fopen(test_active,"r"); assert(file); char bytes[256]={0}; assert(fread(bytes,1,255,file)>0); fclose(file);
	assert(strstr(bytes,"ssid=\"fixture\"")); pthread_mutex_lock(&fixture_lock); assert(network_notices==1); pthread_mutex_unlock(&fixture_lock);
	pthread_mutex_lock(&server.lock); send_reply(&server.monitor,"<3>CTRL-EVENT-CONNECTED\n",strlen("<3>CTRL-EVENT-CONNECTED\n")); pthread_mutex_unlock(&server.lock);
	usleep(20000); pthread_mutex_lock(&fixture_lock); assert(network_notices==1); pthread_mutex_unlock(&fixture_lock);
	wpa_stop(); pthread_mutex_lock(&fixture_lock); assert(ping_workers==1&&ping_exits==1); pthread_mutex_unlock(&fixture_lock); clean_session(); cases+=2;
	pthread_mutex_lock(&server.lock); strcpy(server.status,"wpa_state=DISCONNECTED\n"); pthread_mutex_unlock(&server.lock);
	save(test_saved,""); save(test_active,"retained\n"); assert(!wpa_start(STA_DEVICE)); wait_inactive(); assert(wpa_last_error()==EINVAL);
	file=fopen(test_active,"r"); assert(file); assert(fgets(bytes,sizeof(bytes),file)&&!strcmp(bytes,"retained\n")); fclose(file); clean_session(); cases++;
	save(test_saved,"network={}\n"); pthread_mutex_lock(&server.lock); server.reject_reconfigure=1; pthread_mutex_unlock(&server.lock);
	assert(!wpa_start(STA_DEVICE)); wait_inactive(); assert(wpa_last_error()==EPROTO); clean_session();
	pthread_mutex_lock(&server.lock); server.reject_reconfigure=0; server.malformed_reconfigure=1; pthread_mutex_unlock(&server.lock); cases++;
	save(test_saved,"network={}\n"); assert(!wpa_start(STA_DEVICE)); wait_inactive(); assert(wpa_last_error()==EPROTO); clean_session();
	pthread_mutex_lock(&server.lock); server.malformed_reconfigure=0; pthread_mutex_unlock(&server.lock); cases++;
	assert(!wpa_start(STA_DEVICE)); set_mode(SILENT_PING); wait_inactive(); assert(wpa_last_error()==ETIMEDOUT); clean_session(); set_mode(NORMAL); cases++;
	assert(!wpa_start(STA_DEVICE)); pthread_mutex_lock(&server.lock); server.hold_status=1; server.slow_seen=0; pthread_mutex_unlock(&server.lock);
	struct request_job job={0}; assert(!pthread_create(&job.thread,NULL,sdk_command,&job)); await(&server.slow_seen); wpa_stop();
	assert(!pthread_join(job.thread,NULL)&&job.result==-1&&job.error==ESHUTDOWN); clean_session();
	pthread_mutex_lock(&server.lock); server.hold_status=0; pthread_mutex_unlock(&server.lock); cases++;
	assert(!wpa_start(STA_DEVICE)); pthread_mutex_lock(&fixture_lock); hold_notice=1; notice_entered=sdk_stopped=0; pthread_mutex_unlock(&fixture_lock);
	pthread_mutex_lock(&server.lock); send_reply(&server.monitor,"<3>CTRL-EVENT-CONNECTED\n",strlen("<3>CTRL-EVENT-CONNECTED\n")); pthread_mutex_unlock(&server.lock);
	wait_fixture(&notice_entered);
	pthread_t stopper; assert(!pthread_create(&stopper,NULL,sdk_stop,NULL)); usleep(20000);
	pthread_mutex_lock(&fixture_lock); assert(!sdk_stopped); hold_notice=0; pthread_cond_broadcast(&fixture_changed); pthread_mutex_unlock(&fixture_lock);
	assert(!pthread_join(stopper,NULL)); clean_session(); cases++;
	assert(!wpa_start(STA_DEVICE));
	pthread_mutex_lock(&fixture_lock); hold_notice=1; notice_entered=0; pthread_mutex_unlock(&fixture_lock);
	pthread_t connector; assert(!pthread_create(&connector,NULL,sdk_connect,NULL)); wait_fixture(&notice_entered);
	pthread_mutex_lock(&server.lock); const char *disconnected="<3>CTRL-EVENT-DISCONNECTED\n";
	send_reply(&server.monitor,disconnected,strlen(disconnected)); pthread_mutex_unlock(&server.lock);
	usleep(20000); pthread_mutex_lock(&fixture_lock); assert(!ping_workers); hold_notice=0;
	pthread_cond_broadcast(&fixture_changed); pthread_mutex_unlock(&fixture_lock);
	assert(!pthread_join(connector,NULL)); wait_fixture(&ping_exits);
	assert(!connection_flag&&wpa_is_active()); clean_session(); cases++;
	for(int failure=0;failure<3;failure++) {
		assert(!wpa_start(STA_DEVICE)); assert(wpa_worker_started); assert(!pthread_join(wpa_worker,NULL)); wpa_worker_started=0;
		save(test_saved,"previous credentials\n"); save(test_wps_flag,"button pressed\n");
		wps_reset(test_active,40,3);
		pthread_mutex_lock(&server.lock); wps.reject_save=(failure==1); wps.omit_active=(failure==2);
		const char *connected="<3>CTRL-EVENT-CONNECTED\n"; send_reply(&server.monitor,connected,strlen(connected)); pthread_mutex_unlock(&server.lock);
		wait_fixture(&ping_workers); wait_fixture(&notice_entered);
		file=fopen(test_saved,"r"); assert(file); memset(bytes,0,sizeof(bytes)); assert(fread(bytes,1,sizeof(bytes)-1,file)>0); fclose(file);
		assert(!strcmp(bytes,failure?"previous credentials\n":wps_config));
		assert((access(test_wps_flag,F_OK)==0)==!!failure);
		assert((access(test_wps_connect,F_OK)==0)==!failure);
		assert(wpa_is_active()&&connection_flag); clean_session(); cases++;
	}
	for(int failure=1;failure<=6;failure++) {
		pthread_mutex_lock(&server.lock);strcpy(server.status,"wpa_state=COMPLETED\n");pthread_mutex_unlock(&server.lock);
		pthread_mutex_lock(&fixture_lock);command_failure=failure;pthread_mutex_unlock(&fixture_lock);
		assert(wpa_start(STA_DEVICE)==-1&&errno==(failure==4?ETIMEDOUT:failure==6?ENODATA:EIO)&&!wpa_control&&!connection_flag&&!ping_started);
		pthread_mutex_lock(&fixture_lock);
		assert(network_notices==1&&!ping_workers&&dhcp_stops==((failure!=1)+(failure==2||failure==6))&&dhcp_commands==(failure==2||failure==6)&&route_queries==(failure!=1&&failure!=3)&&route_deletes==(failure==5));
		pthread_mutex_unlock(&fixture_lock);clean_session();cases++;
	}
	assert(count_fds()==descriptors); stop_server(); printf("PASSED_CASES=%d\n",cases); return 0;
}
