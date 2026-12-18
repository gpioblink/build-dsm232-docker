#ifndef CNC_AP_MAC_FILE
#define CNC_AP_MAC_FILE "/sys/class/net/wlan1/address"
#endif
#ifndef CNC_AP_CONTROL
#define CNC_AP_CONTROL "/var/run/hostapd/wlan1"
#endif
int hostapd_stop(void)
{
	char *const down[] = {"/sbin/ifconfig", AP_DEVICE, "down", NULL};
	if (!hostapd_flag) return 0;
	if (cnc_wifi_stop_ap() || cnc_wifi_run_program(down, 3000)) return -1;
	hostapd_flag = 0; return 0;
}
int hostapd_start(char *interface, int invisible)
{
	char *const address[] = {"/sbin/ifconfig", AP_DEVICE, "192.168.8.1", "up", NULL};
	char *const dhcp[] = {"/dlink/udhcpd", "/dlink/udhcp_script/udhcpd.conf", NULL};
	char *const down[] = {"/sbin/ifconfig", AP_DEVICE, "down", NULL};
	int saved_errno;
	/* One firmware interface cannot host the SDK's hidden standby AP. */
	if (invisible) return 0;
	if (!interface || strcmp(interface, AP_DEVICE)) { errno = EINVAL; return -1; }
	if (hostapd_stop()) return -1;
	struct cnc_wifi_channel_result choice;
	if (cnc_wifi_select_ap_channel(interface, 15000, &choice)) return -1;
	if (choice.scan_error)
		fprintf(stderr, "Wi-Fi scan failed (%s); using permitted channel %u\n", strerror(choice.scan_error), choice.channel);
	else
		fprintf(stderr, "Selected AP channel %u from %u fresh BSS records\n", choice.channel, choice.fresh_bss);
	if (cnc_wifi_prepare_ap_config(SOFTAP_CONF, interface, CNC_AP_MAC_FILE, choice.channel)) return -1;
	if (cnc_wifi_start_hostapd("/usr/sbin/hostapd", SOFTAP_CONF, "/var/run/hostapd.pid") ||
	    cnc_wifi_ap_wait_enabled(CNC_AP_CONTROL, 5000) ||
	    cnc_wifi_run_program(address, 3000) || cnc_wifi_run_program(dhcp, 3000)) {
		saved_errno = errno;
		if (!cnc_wifi_stop_ap()) (void)cnc_wifi_run_program(down, 3000);
		errno = saved_errno; return -1;
	}
	hostapd_flag = 1; return 0;
}
