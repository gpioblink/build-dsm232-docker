/* A single joinable worker owns saved-config restoration and the SDK timeout.
 * The monitor owns event delivery; both use atomic SDK connection flags.
 */
static void *wpa_detect(void *argument)
{
	struct cnc_wifi_control *control = argument;
	struct stat status;
	int timeout = firstboot ? STA_TIMEOUT_FIRSTBOOT : STA_TIMEOUT;
	if (!wifimode || !cnc_wifi_control_alive(control)) return NULL;
	pthread_mutex_lock(&wpa_config_lock);
	if (cnc_wifi_restore_station_config(SAVED_CONF, STA_CONF)) {
		int error = errno;
		pthread_mutex_unlock(&wpa_config_lock);
		if (error != ENOENT) {
			fprintf(stderr, "Cannot restore saved station configuration: %s\n", strerror(error));
			cnc_wifi_control_fail(control, error);
		} else if (!firstboot && stat(WPS_FLAG, &status)) {
			mysystem("echo wifi_err ap > /cavium/remotectl_pipe");
		}
		return NULL;
	}
	if (!cnc_wifi_control_alive(control)) { pthread_mutex_unlock(&wpa_config_lock); return NULL; }
	wifi_counter = 1;
	int ret = wpa_send_cmd(WPA_CMD_RECONFIGURE);
	pthread_mutex_unlock(&wpa_config_lock);
	if (ret) { wifi_counter = 0; return NULL; }
	for (int count = 0; count < timeout && wifi_counter && cnc_wifi_control_alive(control); count++) {
		if (wpa_send_cmd(WPA_CMD_WPASTATE)) break;
		if (current_wpa_state == WPA_COMPLETED) {
			wpa_connected(NULL); break;
		}
		sleep(1);
	}
	if (wifi_counter && cnc_wifi_control_alive(control) && !connection_flag)
		mysystem("echo wifi_err ap > /cavium/remotectl_pipe");
	wifi_counter = 0;
	return NULL;
}
