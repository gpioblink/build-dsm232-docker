#ifndef CNC_WPA_CONTROL_DIR
#define CNC_WPA_CONTROL_DIR "/var/run/wpa_supplicant"
#endif
#ifndef CNC_WPA_TIMEOUT_MS
#define CNC_WPA_TIMEOUT_MS 3000
#endif
/* All control-object references are drained before free/restart. */
static pthread_mutex_t wpa_registration_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t wpa_handle_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t wpa_config_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t wpa_command_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wpa_references_idle = PTHREAD_COND_INITIALIZER;
static struct cnc_wifi_control *wpa_control;
static unsigned int wpa_references;
static int wpa_stopping, wpa_worker_started;
static pthread_t wpa_worker;
static void *wpa_detect(void *argument);

static struct cnc_wifi_control *wpa_get_control(void)
{
	struct cnc_wifi_control *control;
	pthread_mutex_lock(&wpa_handle_lock);
	control = wpa_stopping ? NULL : wpa_control;
	if (control) wpa_references++;
	pthread_mutex_unlock(&wpa_handle_lock);
	if (!control) errno = ENOTCONN;
	return control;
}
static void wpa_put_control(void)
{
	pthread_mutex_lock(&wpa_handle_lock);
	if (!--wpa_references) pthread_cond_broadcast(&wpa_references_idle);
	pthread_mutex_unlock(&wpa_handle_lock);
}
static int wpa_is_active(void)
{
	struct cnc_wifi_control *control = wpa_get_control();
	int active = control && cnc_wifi_control_alive(control);
	if (control) wpa_put_control();
	return active;
}
static int wpa_last_error(void)
{
	struct cnc_wifi_control *control = wpa_get_control();
	int error = cnc_wifi_control_error(control);
	if (control) wpa_put_control();
	return error;
}
static int wpa_status_reply(const unsigned char *reply)
{
	const char *line = (const char *)reply;
	do {
		if (!strncmp(line, "wpa_state=", 10) && line[10] && line[10] != '\n') return 1;
		line = strchr(line, '\n');
	} while (line && *++line);
	return 0;
}
static int wpa_send_cmd(int command)
{
	static const char *const commands[] = {
		NULL, "PING", "STATUS", "DISCONNECT", "REASSOCIATE", "RECONFIGURE",
		"TERMINATE", "STATUS"
	};
	struct cnc_wifi_control *control;
	unsigned char reply[MAX_WPA_DATA + 1];
	size_t length = sizeof(reply);
	int ret, saved_errno;
	if (command < WPA_CMD_PING || command > WPA_CMD_WPASTATE) { errno = EINVAL; return -1; }
	control = wpa_get_control(); if (!control) return -1;
	pthread_mutex_lock(&wpa_command_lock);
	ret = cnc_wifi_control_request(control, commands[command], (char *)reply, &length);
	if (!ret && ((length >= 4 && !memcmp(reply, "FAIL", 4)) ||
		(command == WPA_CMD_PING && (length != 5 || memcmp(reply, "PONG\n", 5))) ||
		((command == WPA_CMD_STATUS || command == WPA_CMD_WPASTATE) && !wpa_status_reply(reply)) ||
		(command >= WPA_CMD_DISCONNECT && command <= WPA_CMD_TERMINATE &&
		 (length != 3 || memcmp(reply, "OK\n", 3))))) {
		errno = EPROTO; ret = -1;
	}
	if (!ret && !wpa_receive_packet(reply, length, command)) { errno = EPROTO; ret = -1; }
	saved_errno = errno;
	if (ret) cnc_wifi_control_fail(control, saved_errno);
	pthread_mutex_unlock(&wpa_command_lock);
	wpa_put_control(); errno = saved_errno; return ret;
}
static void wpa_event(unsigned char *data, size_t length, void *unused)
{
	(void)unused;
	wpa_recv(data, length);
}
/* Called with registration_lock held, never from the event callback. */
static void wpa_stop_locked(void)
{
	struct cnc_wifi_control *control;
	pthread_mutex_lock(&wpa_handle_lock);
	wpa_stopping = 1; control = wpa_control;
	pthread_mutex_unlock(&wpa_handle_lock);
	wifi_counter = 0;
	if (control) cnc_wifi_control_stop(control);
	if (wpa_worker_started) { pthread_join(wpa_worker, NULL); wpa_worker_started = 0; }
	wpa_stop_ping();
	pthread_mutex_lock(&wpa_handle_lock);
	while (wpa_references) pthread_cond_wait(&wpa_references_idle, &wpa_handle_lock);
	wpa_control = NULL;
	pthread_mutex_unlock(&wpa_handle_lock);
	cnc_wifi_control_destroy(control);
	connection_flag = pong_received = 0;
}
void wpa_stop(void)
{
	pthread_mutex_lock(&wpa_registration_lock);
	wpa_stop_locked();
	pthread_mutex_unlock(&wpa_registration_lock);
}
static int wpa_start(char *interface)
{
	struct cnc_wifi_control *control = NULL;
	char endpoint[108];
	int ret = -1, saved_errno;
	if (!interface) interface = STA_DEVICE;
	if (!*interface || strlen(interface) >= sizeof(wifi_device)) { errno = EINVAL; return -1; }
	pthread_mutex_lock(&wpa_registration_lock);
	pthread_mutex_lock(&wpa_handle_lock);
	if (wpa_control) { pthread_mutex_unlock(&wpa_handle_lock); errno = EBUSY; goto out; }
	pthread_mutex_unlock(&wpa_handle_lock);
	strcpy(wifi_device, interface);
	connection_flag = pong_received = wifi_counter = 0; current_wpa_state = WPA_UNKNOWN;
	if (snprintf(endpoint, sizeof(endpoint), "%s/%s", CNC_WPA_CONTROL_DIR, interface) >= (int)sizeof(endpoint)) {
		errno = ENAMETOOLONG; goto out;
	}
	if (cnc_wifi_control_open(&control, endpoint, CNC_WPA_TIMEOUT_MS, wpa_event, NULL)) goto out;
	pthread_mutex_lock(&wpa_handle_lock);
	wpa_control = control; wpa_stopping = 0;
	pthread_mutex_unlock(&wpa_handle_lock);
	if (wpa_send_cmd(WPA_CMD_PING) || wpa_send_cmd(WPA_CMD_WPASTATE)) goto fail;
	if (current_wpa_state == WPA_COMPLETED) wpa_connected(NULL);
	if (!cnc_wifi_control_alive(control)) { errno = cnc_wifi_control_error(control); goto fail; }
	ret = pthread_create(&wpa_worker, NULL, wpa_detect, control);
	if (ret) { errno = ret; goto fail; }
	wpa_worker_started = 1; ret = 0; goto out;
fail:
	saved_errno = errno; wpa_stop_locked(); errno = saved_errno; ret = -1;
out:
	saved_errno = errno; pthread_mutex_unlock(&wpa_registration_lock); errno = saved_errno; return ret;
}

static int wpa_save_wps(void)
{
	struct cnc_wifi_control *control = wpa_get_control();
	int ret, saved_errno;
	if (!control) return -1;
	pthread_mutex_lock(&wpa_config_lock);
	ret = cnc_wifi_save_wps(control, STA_CONF, SAVED_CONF);
	saved_errno = errno;
	pthread_mutex_unlock(&wpa_config_lock);
	wpa_put_control(); errno = saved_errno; return ret;
}
