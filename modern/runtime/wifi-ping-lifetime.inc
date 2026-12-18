static pthread_mutex_t ping_lock = PTHREAD_MUTEX_INITIALIZER;
static struct cnc_wifi_ping *wpa_ping_control;
static int ping_started;
static void wpa_stop_ping(void)
{
 int previous;
 pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous);
 pthread_mutex_lock(&ping_lock);
 if (wpa_ping_control) {
  if (cnc_wifi_ping_destroy(wpa_ping_control)) perror("Cannot stop network keepalive");
  else { wpa_ping_control = NULL; ping_started = 0; }
 }
 pthread_mutex_unlock(&ping_lock);
 pthread_setcancelstate(previous, NULL);
}
static void wpa_start_ping(const char *interface)
{
 int previous;
 pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous);
 pthread_mutex_lock(&ping_lock);
 if (wpa_ping_control) {
  if (cnc_wifi_ping_destroy(wpa_ping_control)) { perror("Cannot replace network keepalive"); goto out; }
  wpa_ping_control = NULL; ping_started = 0;
 }
 if (cnc_wifi_ping_open(&wpa_ping_control, interface, NULL, 30000, 2000)) perror("Cannot start network keepalive");
 else ping_started = 1;
out:
 pthread_mutex_unlock(&ping_lock);
 pthread_setcancelstate(previous, NULL);
}
